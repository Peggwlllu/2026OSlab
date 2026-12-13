# Lab 4 设计笔记：进程上下文切换与调度策略

学号：`2024302111379`（`LAB4_POLICY_ID = 9`：2 级优先级 + 8 tick 老化机制；`LAB2_TICK = 3`；默认票数基线 `7 + sid % 13 = 9`）。

## 1. 起点自查与设计前自测

### 1.1 Lab 3 基线与 Lab 4 目标对照自查

| 项目 | Lab 3 结束时实现 | Lab 4 重构后实现 |
| --- | --- | --- |
| 进程表的锁 | 无细粒度锁（单核关中断隐式互斥） | 每进程一把 `p->lock`，父子关系与 `ZOMBIE` 检查另用全局 `wait_lock`（固定锁序 `wait_lock -> p->lock`） |
| 调度器上下文 | 静态全局变量 `scheduler_context` | `struct cpu cpus[NCPU]` 每核独立调度器上下文 `context`、当前进程指针 `proc`、关中断嵌套 `noff`、`intena` 及轮转游标 `rr_idx` |
| 自旋锁嵌套计数 | 未实现 `spinlock` | 置于 `struct cpu`（`noff`/`intena`），`holding(lk)` 判定 `lk->locked && lk->cpu == mycpu()`（支持双核归属判定） |
| 让出 CPU 时机 | 仅在 `consoleread`/`wait` 主动让出 | 增设 `usertrap()` 时钟中断抢占点（按 `LAB2_TICK = 3` 个 tick 调用 `yield()`） |
| 调度顺序 | 固定下标扫描 `proc[]` | 两轮 `prio = 1 -> 0` + 每核轮转起始游标 `rr_idx`（实现 2 级优先级 + 8 tick 老化） |
| 休眠与唤醒 | 仅针对 `wait`/`consoleread` 简版切换 | 标准 `sleep(chan, lk)` / `wakeup(chan)`，支持任意自旋锁配合（`cons_lock`、`tickslock`、`wait_lock`） |

### 1.2 设计前自测用例

| 用例 | 操作与输入 | 预期行为 | 实测结果 |
| --- | --- | --- | --- |
| 老化前优先级独占（`prio_test` 用例一） | 父进程设高票（100），子进程 `pl` 设低票（1 -> 优先级 0）、`ph` 设高票（20 -> 优先级 1）；各跑 1 个初始化片后在 3 tick 窗口采样，再等待 10 tick 复采 | 前 8 tick 内 `pl` 处于 `prio 0` 应得 `0` tick；等待超过 8 tick 后 `pl` 老化升至 `prio 1` 获得 CPU | `pre=3:0`, `post=9:3` |
| 多窗口比例与零饥饿（`prio_test` 用例二） | 连续 4 个 24 tick 窗口观测高/低优先级纯计算进程增量 `delta_cpu` | 每个窗口低优先级均有进展（无饥饿），累计占比满足高优先级主导（> 2:1） | `ratio=72:24` (`PASS: prio_test`) |

## 2. 上下文切换、状态机与调度器栈

### 2.1 `swtch.S` 与 `struct context`

- 两个参数通过 `a0`（`old`，指向切出方的 `struct context`）和 `a1`（`new`，指向切入方的 `struct context`）传入。
- 仅保存并恢复 14 个被调用者保存寄存器（`ra, sp, s0–s11`，偏移 `0..104`），不保存调用者保存寄存器（`t0–t6, a0–a7`）与 `gp/tp`——因为 `swtch` 是按 RISC-V C ABI 发起的函数调用，编译器已在调用点前在各自内核栈上保护了活跃的调用者保存值。
- 恢复 `ra` 后执行 `ret`：对于曾调用 `sched()` 切出的进程，跳转到 `sched()` 中 `swtch` 的下一条指令；对于 `allocproc()` 新建的进程，`p->context.ra = (uint64)forkret`、`p->context.sp = p->kstack + PGSIZE`，首次切入时从 `forkret()` 开始执行（首行 `release(&myproc()->lock)` 后调用 `usertrapret()`）。

### 2.2 进程状态机（含触发函数与持锁标注）

```mermaid
stateDiagram-v2
    [*] --> UNUSED: procinit()
    UNUSED --> USED: allocproc() [持 p->lock]
    USED --> RUNNABLE: userinit() / proc_fork() [持 p->lock]
    RUNNABLE --> RUNNING: scheduler() 选中后 [持 p->lock]
    RUNNING --> RUNNABLE: yield() [持 p->lock]
    RUNNING --> SLEEPING: sleep(chan, lk) [持 p->lock, 已放 lk]
    SLEEPING --> RUNNABLE: wakeup(chan) / proc_kill() [持目标 p->lock]
    RUNNING --> ZOMBIE: proc_exit() [先持 wait_lock 再持 p->lock, 进 sched 前放 wait_lock]
    ZOMBIE --> UNUSED: proc_wait()->freeproc() [持 wait_lock 与 np->lock]
```

### 2.3 调度器栈必要性与 Lab 0 时序对照

进程 A 调用 `proc_exit()` 时会变为 `ZOMBIE`，随后其他核心或父进程的 `proc_wait()->freeproc()` 可能立即回收 A 的 `p->kstack`；若直接在 A 的内核栈上执行调度并切往进程 B，A 的栈在回收窗口期会破坏甚至产生 Use-After-Free。因此必须经由每个 CPU 独立的调度器栈（`boot_stack` 中 `cpu->context.sp`）中转：
`用户态断点 -> trampoline.S:uservec -> usertrap -> yield -> sched -> swtch -> scheduler(CPU 调度栈) -> swtch -> sched/forkret -> usertrapret -> trampoline.S:userret -> 回到断点`。

## 3. `sched()` 不变式、丢失唤醒与锁序

### 3.1 `sched()` 四条不变式与跨 `swtch` 锁交接

`sched()` 入口强制检查：`holding(&p->lock)`、`mycpu()->noff == 1`、`p->state != RUNNING`、`!intr_get()`。调用 `sched()` 前保存并在返回后恢复 `mycpu()->intena`，确保每个进程独立的关中断前置状态不被切换期间运行的其他进程覆盖。

`p->lock` 必须跨越 `swtch` 保护“修改状态 + 离开/进入内核栈”的原子过程：
- `yield()` / `sleep()` / `proc_exit()` 获取 `p->lock` 并切向调度器，由 `scheduler()` 在 `swtch` 返回后执行 `release(&p->lock)`；
- `scheduler()` 获取目标 `p->lock` 并切入目标进程，由目标进程在 `sched()` 返回后（或新进程的 `forkret()` 首行）执行 `release(&p->lock)`。

### 3.2 丢失唤醒（Lost Wakeup）推演、实验复现与锁序

```mermaid
sequenceDiagram
    participant P as 父进程 (Hart 0, wait)
    participant C as 子进程 (Hart 1, exit)
    Note over P: 若 sleep 先 release(&wait_lock) 再 acquire(&p->lock)
    P->>P: release(&wait_lock)
    C->>C: acquire(&wait_lock); wakeup(P) 见 P.state==RUNNING 跳过
    P->>P: acquire(&p->lock); P.state = SLEEPING; sched()
    Note over P: 唤醒信号永久丢失，父进程死锁在 wait
```

- **动手复现实验记录**：在 `sleep(chan, lk)` 中通过 `-DLAB4_REPRO_LOST_WAKEUP` 临时改为“先 `release(lk)`、空转 100 万次、再 `acquire(&p->lock)`”，在 `-smp 2` 下运行 `bench`，串口输出仅停留在 `sh> bench` 后超时（6.13 秒内无任何 `RESULT` 输出，`PASS seen: False`），复现了父进程在第一轮 `fork/exit/wait` 中永久阻塞的现象；恢复“先 `acquire(&p->lock)`、再 `release(lk)`”后，`bench` 在 `-smp 1`（`avg_fork_wait=3905`）与 `-smp 2`（`avg_fork_wait=4061`）均快速通过。
- **辅助规则**：`wakeup(chan)` 跳过 `myproc()` 避免重入自锁；`proc_exit` 不提前清空 `mycpu()->proc`（由 `scheduler()` 在 `swtch` 返回后清零）；`wait`/`exit` 严格遵循 **`wait_lock -> p->lock`** 单向锁序；`pause(n)` 基于 `tickslock` 与 `sleep(&ticks, &tickslock)` 实现，时钟中断持 `tickslock` 递增 `ticks` 并 `wakeup(&ticks)`；`kill(pid)` 仅置 `killed = 1` 并在目标 `SLEEPING` 时置 `RUNNABLE`（绝不在 `kill` 中直接释放目标页表/内核栈，防止目标正在其他核心内核态运行其栈或被父进程并发 `wait` 回收引发崩溃）。

## 4. 观测接口与个人调度策略（ID 9）

### 4.1 Tick 口径与系统调用语义

- **Tick 与时间片口径**：一次时钟中断为 1 tick（`TIMER_INTERVAL = 1,000,000` cycles ≈ 0.1s）；时间片长度 `LAB2_TICK = 3` 表示每连续运行 3 个用户态时钟中断后在 `usertrap()` 触发抢占 `yield()`。
- **新增接口**：
  - `pause(n)`（13）：按 `ticks` 休眠 `n` 个时钟中断；
  - `kill(pid)`（6）：置 `killed` 并唤醒睡眠目标；
  - `schedstat(pid, &cpu_ticks, &last_slice_ticks)`（23）：仅在从用户态进入 `usertrap()` 时钟中断时对当前进程递增 `cpu_ticks` 与 `last_slice_ticks`；`scheduler()` 切入前清零 `last_slice_ticks`；查询持 `p->lock` 读计数后释放锁再 `copyout`（`pid = -1` 查自身，已退出进程返回 `-1`）；
  - `time_rdtime()`（24）：返回 `r_time()`（已在 `start.c` 设置 `mcounteren` 允许 S 态读取 `time` CSR）；
  - `setickets(n)`（25）：`n < 1` 返回 `-1`；记录 `tickets = n`，并映射策略优先级：`n < 9`（`DEFAULT_TICKETS = 7 + sid % 13`）设为低优先级 `0`，`n >= 9` 设为高优先级 `1`。

### 4.2 策略 ID 9（2 级优先级 + 8 tick 老化）实现细节

- **元数据放置**：`cpu_ticks`、`last_slice_ticks`、`tickets`、`base_prio`、`eff_prio`、`wait_ticks` 均直接内嵌在 `struct proc` 内，随 `p->lock` 统一互斥保护；`allocproc()` 初始化默认 `tickets = 9`、`base_prio = eff_prio = 1`、`wait_ticks = 0`（`fork` 子进程取默认值以便各进程独立启动，测试通过 `setickets` 显式配置）。
- **两步选择与防同级饥饿**：`scheduler()` 维护每核游标 `c->rr_idx`，按 `prio = 1 -> 0` 两轮从 `(c->rr_idx + 1) % NPROC` 起环形扫描 `proc[]`，确保同优先级下公平轮转而不偏向低槽位。
- **老化与防垄断**：主核每次时钟中断调用 `proc_on_tick()`，对所有 `RUNNABLE` 进程递增 `wait_ticks`，当 `wait_ticks >= 8` 且 `eff_prio < 1` 时提升为 `eff_prio = 1`；当高优先级（或老化提升后的低优先级）进程在 `usertrap()` 耗尽 3 tick 时间片抢占让出时，重置 `p->eff_prio = p->base_prio` 与 `p->wait_ticks = 0`。

## 5. 双核对称多处理（`-smp 2`）挑战实现要点

对照手册 7 项要点全部落地：
1. `kernel/entry.S`（`!LAB1_ONLY`）为 `NCPU` 分配独立 12KB 启动栈，主核清零 BSS 并置 `bss_ready` 屏障后放行从核（保留 `-DLAB1_ONLY` 原版单栈以维持 Lab 1 `test_lab1.py` 回归）。
2. `start.c` 写入 `w_tp(r_mhartid())`；`usertrapret()` 改为 `p->trapframe->kernel_hartid = r_tp()`；`vectors.S` 的 `kernelvec` 不恢复 `tp`，确保各核 `tp` 恒等于自身硬件 `hartid`。
3. `main.c` 使用 `volatile int started` + `__sync_synchronize()` 屏障：仅 Hart 0 打印 Banner、初始化共享内核结构与 `userinit()`，从核等待 `started != 0` 后仅执行 `kvminithart()`、`trapinithart()`、`plicinithart()` 并加入 `scheduler()`。
4. `spinlock` 记录 `lk->cpu = mycpu()`，`holding(lk)` 校验 `lk->locked && lk->cpu == mycpu()`；同时为 `kmem.lock`、`pr_lock`、`cons_lock`、`uart_tx_lock`、`pid_lock` 补齐并发锁保护。
5. `vectors.S` 与 `trap.c` 使用 per-hart `timer_scratch[NCPU][5]` 编程 `CLINT_MTIMECMP(hart)`，`plicinithart()` 与 `handle_interrupt()` 按 `cpuid()` 访问各核 PLIC 上下文；全局 `ticks++`、`wakeup(&ticks)` 与 `proc_on_tick()` 限定仅由 `cpuid() == 0` 执行。
6. `Makefile` 增加 `CPUS ?= 1` 与 `-smp $(CPUS)` 参数，并通过 `tests/test_lab4.py` 同时自动化验证 `-smp 1` 与 `-smp 2`。

## 6. 思考题要点

1. **`swtch` 仅保存 14 个寄存器的依据与全保存代价**：`swtch` 由内核 C 代码按函数调用约定发起，调用者保存寄存器（`t0–t6, a0–a7`）及 `ra` 的栈帧契约由编译器在调用点前后通过栈保存完成；目标进程恢复后从 `ra` 返回至上次调用 `sched()` 的断点（或 `forkret`），无需显式保存 PC。若保存全部 31 个通用寄存器虽功能可行，但会使 `struct context` 膨胀至 248+ 字节、每次切换增加 34 次访存，且无法利用编译器活跃寄存器分析。
2. **A 用户态到 B 用户态的栈切换路径**：
   - A 用户栈 →（`trampoline.S:uservec` 切至 `p->kstack`）→ A 内核栈（`usertrap -> yield -> sched -> swtch`）→ 调度器 CPU 栈（`scheduler()` 选 B 后 `swtch`）→ B 内核栈（`sched/forkret -> usertrapret`）→（`trampoline.S:userret` 从 `TRAPFRAME` 恢复）→ B 用户栈。
3. **不持 `p->lock` 先释放外部锁的丢失唤醒序列**：若进程 A 在 `sleep(p, &wait_lock)` 中先执行 `release(&wait_lock)` 再 `acquire(&p->lock)`，则释放锁后与置 `SLEEPING` 前的窗口内，另一 CPU 上的子进程 B 可抢得 `wait_lock` 并完成 `proc_exit -> wakeup(A)`；此时 A 仍为 `RUNNING`，`wakeup` 跳过 A；随后 A 获得 `p->lock` 将状态设为 `SLEEPING` 并 `sched()`，由于 B 已退出不会再有后续唤醒，A 将永久阻塞在 `wait()`。

## 7. 验证记录

| 检查项 | 命令 | 实测结果 |
| --- | --- | --- |
| Lab 1 回归 | `make test` | 通过（含 `-smp 4` 零异常与 Banner 精确匹配） |
| Lab 2 回归 | `make test-lab2` | 通过（5 项串口与中断测试全通过） |
| Lab 3 回归 | `make dump && make test-lab3` | 通过（`DUMP-PAGETABLE`、`lab3test`、`badaccess`、`memcap` 全通过） |
| Lab 4 单核验证（`-smp 1`） | `make test-lab4` | `alt` 11 次交替抢占；`bench` `avg_fork_wait=3905, concurrent_children=8`；`prio_test` `pre=3:0, post=9:3, ratio=72:24`；`dumppagetable` 通过 |
| Lab 4 双核挑战（`-smp 2`） | `make test-lab4` | 单次 Banner；`bench` `avg_fork_wait=4061, concurrent_children=8`；`alt`、`badaccess`、`dumppagetable` 全通过 |
