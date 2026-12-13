# Lab 3 设计笔记：SV39 三级页表与物理内存管理

学号：`2024302111379`（`LAB3_ALLOC_ORDER = 2` 中点向外、`LAB3_GUARD_PAGES = 2`、`LAB3_MEMCAP_DELTA = 3`）。

## 1. 设计前写下的自测用例

| 用例 | 操作与输入 | 预期行为 | 实测结果 |
| --- | --- | --- | --- |
| 保护页防溢出（`lab3test` `SELFTEST-1`） | 子进程向用户栈底下方 8 字节（落入 `LAB3_GUARD_PAGES` 空洞）越界读 | 触发 `scause=0xd`（Load Page Fault），`usertrap` 终止子进程（`status=-1`），内核与 `sh` 存活 | `SELFTEST-1 PASS` |
| 跨物理页受控拷贝与权限拦截（`lab3test` `SELFTEST-2`） | `sbrk(8192)` 申请两页（中点分配器给出不相邻物理页），在 `p+4080` 构造跨页 32 字节串调用 `write`；尝试 `write` 读取 `TRAPFRAME`、`read` 写入地址 `0` | 32 字节完整输出无损；对无 `PTE_U` 的 `TRAPFRAME` 与无 `PTE_W` 的代码页均返回 `-1` | `SELFTEST-2 PASS` |

## 2. 物理页分配器（`kernel/kalloc.c`）

- **托管范围与配额记账**：以链接脚本导出的 `kernel_end` 向上 4KB 对齐作为起始物理地址 `pa_start`；总页数 `total_pages = (PHYSTOP - pa_start) / PGSIZE`，扣除 `LAB3_MEMCAP_DELTA`（3 页）得到配额上限 `cap_pages` 与托管上界 `pa_end`。`kmem.free_pages` 实时记录剩余可用页数，耗尽时 `kalloc()` 返回 `0`。
- **数据结构选型（位图 vs 有序单链表）**：
  - 若采用单向有序空闲链表实现 `LAB3_ALLOC_ORDER` 顺序语义，单次释放需线性扫描插入，复杂度为 $O(n)$；在 `memcap` 约 3.2 万页批量释放场景下退化为 $O(n^2)$，耗时极长。
  - 本实验采用 **4KB 静态位图**（`MAX_PAGES = 32768` 对应 512 个 `uint64`，`1` 表示空闲）配合分段搜索提示（`right_hint` / `left_hint`）：`kfree` 为严格 $O(1)$，`kalloc` 仅扫描非零字并通过 64 位二分位扫描（`ctz64`/`clz64`）定位，均摊复杂度接近 $O(1)$。实测 `memcap` 分配并回收全内存仅耗时 `0.19s`。
- **分配顺序（`LAB3_ALLOC_ORDER = 2`）**：设 `mid = cap_pages / 2`，`pick_free_index` 分别查找 `>= mid` 的最近空闲页 `right_idx` 与 `< mid` 的最近空闲页 `left_idx`，按 $|idx - mid|$ 最小分配（等距优先 `right_idx`），产生 `mid, mid+1, mid-1, mid+2, mid-2, ...` 的由中心向外扩展序列。
- **垃圾填充与清零**：`kinit` 与 `kfree` 在将页面标为空闲前写入 `0x01` 字节模式（先写后置位），暴露释放后悬挂指针读；`kalloc` 在清位后整页清零再返回，防止前序进程或内核残留数据泄露给新用户。

## 3. SV39 页表遍历与 `mappages` 回滚不变式（`kernel/vm.c`）

- **三级索引与叶子判定**：`PX(level, va)` 按 `12 + 9 * level` 右移并掩码 `0x1ff` 提取 `VPN[2]/VPN[1]/VPN[0]`。中间页表项仅置 `PTE_V` 且 `R/W/X` 全为 `0`；叶子页表项至少置位一个 `R/W/X` 权限位。`walk(pagetable, va, alloc)` 返回第 0 级叶子 PTE 的指针 `pte_t *`，以便 `mappages`、`uvmunmap`、`uvmcopy` 直接读写权限位和物理页号。
- **重复映射策略**：若目标虚拟页已有 `PTE_V`，`mappages` 触发 `panic("mappages: remap")`，将冲突视为内核级逻辑错误并在开发期立即暴露，避免静默覆盖。
- **`mappages` 回滚不变式与资源所有权**：
  - 维护不变式：**任何静止态 SV39 页表中不存在空中间页表**（除根 L2 外，所有有效 L1/L0 均至少含一个有效表项）。
  - 所有权边界：`mappages` 仅负责管理映射过程中自身通过 `kalloc` 申请的中间页表物理页；调用方传入的待映射数据物理页 `pa` 仍归调用方管理与释放。
  - 回滚路径：若 `walk` 在同一页内先申请了 L1、随后申请 L0 失败，`walk` 立即清零 `*p2` 并 `kfree(l1)`；若 `mappages` 在第 $k$ 页失败（$k > 0$），则从第 $0$ 页起清零前 $k$ 个叶子 PTE，执行 `sfence_vma()`，并调用 `prune_empty_tables` 自底向上（先 2MB 粒度的 L0，再 1GB 粒度的 L1）回收所有变空的中间页表页，最终返回 `-1`。内核自测 `LAB3_KERNEL_SELFTEST` 已验证失败后可用物理页数与原映射完全守恒。

## 4. 内核地址空间与分页启用

```text
虚拟地址空间（kernel_pagetable）
0x0c000000 .. 0x0c400000  PLIC 寄存器                  rw--  (外设驱动访问)
0x10000000 .. 0x10001000  UART0 寄存器                 rw--  (串口输入输出)
0x80000000 .. PHYSTOP     内核镜像 + 全部可用 RAM 恒等映射 rwx-  (阶段性过渡配置)
KSTACK(p)  .. +4KB        NPROC 个进程内核栈（下带保护页） rw--  (对应 memlayout.h / lab0)
0x3ffffff000 (TRAMPOLINE) 跳板代码页（与用户页表同址）    r-x-
```

- **权限过渡说明**：由于课程预置 `kernel/kernel.ld` 未导出代码段末尾符号 `etext`，无法在链接期分离内核只读代码与可写数据，因此对 `[KERNBASE, PHYSTOP)` 统一映射为 `PTE_R | PTE_W | PTE_X` 作为本实验已知设计约束。
- **CLINT 映射舍弃原因**：本内核的定时器中断初始化（`timerinit`）与重装（`machine_timervec`）在 M 态物理地址模式下执行，S 态不直接读写 CLINT MMIO，仅通过 `sip`（SSIP）与时间 CSR 交互，因此不在内核页表中映射 CLINT。
- **TLB 刷新与多核原则**：`kvminithart()` 在写入 `satp = MAKE_SATP(kernel_pagetable)` 前后均执行 `sfence.vma zero, zero`，避免切换前未完成访存乱序以及切换后命中旧地址缓存。本实验单核运行；在多核环境中 `sfence.vma` 仅刷新当前 hart 的 TLB，跨核修改共享内核映射还需配合 IPI 通知其他核刷新。

## 5. 用户页表、受控拷贝与地址空间管理

### 5.1 用户布局与 `dump_pagetable` 对照（`sh` 实测）

```text
DUMP-PAGETABLE begin
L2 va=0x0 pa=0x83fbf000 perm=----
L1 va=0x0 pa=0x84050000 perm=----
LEAF va=0x0 pa=0x8404f000 perm=r-xu        <-- 代码与只读数据段（禁写）
LEAF va=0x1000 pa=0x83fbe000 perm=rw-u     <-- 数据与 BSS 段
LEAF va=0x4000 pa=0x84051000 perm=rw-u     <-- 用户栈（0x2000~0x4000 为 2 页 guard 空洞）
L2 va=0x3fc0000000 pa=0x8404e000 perm=----
L1 va=0x3fffe00000 pa=0x83fc0000 perm=----
LEAF va=0x3fffffe000 pa=0x83fc3000 perm=rw-- <-- TRAPFRAME（仅 S 态访问）
LEAF va=0x3ffffff000 pa=0x80003000 perm=r-x- <-- TRAMPOLINE（同址映射）
DUMP-PAGETABLE end
```

- **A/D 位管理**：本实现由 QEMU/RISC-V 硬件在首次访问或写入时自动管理 A/D 位（未要求 `menvcfg.ADUE` 缺失时的软件模拟异常，实际 QEMU 6.2 正常通过），`dump_pagetable` 按 ABI v2 规范仅输出 `R/W/X/U` 四位。
- **段级权限传递链路**：`Makefile` 由不可修改的 `user/user.ld` 派生 `build/user-page.ld`，在 `.data` 前插入 `. = ALIGN(0x1000)` 确保只读段与可写段分离于不同物理页；`support/gen_userimg.py` 通过 `readelf -W -h -S` 提取 `text_limit`、`memsz` 与 `entry_va` 写入 `_uprog_table`；`proc_exec` 据此为 `[0, text_limit)` 赋予 `PTE_R | PTE_X | PTE_U`，为 `[text_limit, PGROUNDUP(memsz))` 赋予 `PTE_R | PTE_W | PTE_U`。同时彻底移除 Lab 2 为 Bare 模式引入的固定基址重链接（`lab2-bare.ld`），所有用户程序恢复从虚拟地址 `0` 链接。
- **保护页（`LAB3_GUARD_PAGES = 2`）**：位于数据段末与用户栈底之间，不分配物理页且保持 `PTE_V = 0`。当用户栈向下溢出或野指针访问空洞时，硬件触发 `scause = 13/15` 缺页异常；`usertrap` 首行切回 `kernelvec` 后捕获该同步异常，打印诊断信息并调用 `proc_exit(-1)` 终止故障进程，内核保持正常调度。
- **陷入向量切换时序**：预置 `trampoline.S` 的 `uservec` 切换 `satp` 后不修改 `stvec`，因此 `usertrap()` 第一条指令必须执行 `w_stvec((uint64)kernelvec)`；返回用户态时在 `usertrapret()` 关中断后将 `stvec` 设为 `TRAMPOLINE + (uservec - trampoline)`，并通过高地址函数指针跳转至 `TRAMPOLINE` 中的 `userret(MAKE_SATP(p->pagetable))` 原子切换页表并执行 `sret`。

### 5.2 受控拷贝与直接解引用清理

采用 **按页查表权限校验 + 分页块拷贝** 策略（`copyin`、`copyout`、`copyinstr`、`uvm_check_access`）：对用户缓冲区跨越的每一页调用 `walkaddr_perm` 校验 `PTE_V | PTE_U | PTE_R`（或 `PTE_W`），再经内核恒等映射直接按块复制页内连续区间。相较逐字节查表，块拷贝在大缓冲区场景开销更低，同时严格阻断跨页越界及伪造 `TRAPFRAME`/内核地址攻击。

经 `grep -rnE "copyin|copyout|copyinstr|uvm_check_access|proc_user_range|LIVE_FRAME|LAB2_USER" kernel/` 审计确认：Lab 2 的 `proc_user_range` 与直接类型强转已彻底移除，`sys_read`、`sys_write`、`sys_exec`、`proc_wait`、`consoleread` 均已全部切换为受控拷贝接口。

### 5.3 进程控制块与 `fork` / `exec` / `sbrk`

- **`struct proc` 演进**：新增 `pagetable`、`trapframe`、`kstack`、`sz`、`heap_base`、`context`、`parent`、`xstate`、`state`。`allocproc` 分配 `trapframe` 与根页表，`exec` 原子替换 `pagetable`/`sz`，`swtch` 在内核栈间切换调度，`freeproc` 由父进程 `proc_wait` 回收僵尸进程时释放 `trapframe` 与用户页表。
- **`fork` 深拷贝**：`uvmcopy` 逐页复制 `[0, p->sz)`，遇到 `LAB3_GUARD_PAGES` 空洞时直接 `continue` 跳过；不拷贝 `TRAMPOLINE`（全局只读共享同一物理代码页）与 `TRAPFRAME`（每个进程拥有独立物理 `p->trapframe` 页，仅由 `fork` 复制寄存器快照，避免两进程共享现场）。OOM 时立即回收已分配子页表并返回 `-1`。
- **`exec` 原子重建**：在新建 `new_pt` 上完成代码段、数据段、用户栈全部映射后，才将 `p->pagetable` 切换为 `new_pt` 并调用 `proc_freepagetable(old_pt, old_sz)`；任一步分配失败立即销毁 `new_pt`，保证原进程地址空间与执行上下文完好无损。
- **`sbrk`（`SYS_sbrk = 12`）**：本实验统一按 `SBRK_EAGER` 处理（收到 `SBRK_LAZY` 请求时同样立即分配物理页并建映射）。`n > 0` 调用 `uvmalloc`，若配额耗尽则由 `uvmdealloc` 回滚本次全部已建页面与空页表并返回 `-1`，`p->sz` 保持不变；`n < 0` 调用 `uvmdealloc` 收缩堆空间且不允许低于 `p->heap_base`。

## 6. 思考题要点

1. **TLB 未命中访存次数与硬件机制**：SV39 三级页表发生一次 TLB 未命中时，MMU 需顺序访问 L2、L1、L0 三级页表各 1 次以取得物理页号，加上最终读取目标数据本身 1 次，共需 **4 次** 物理内存访问。现代处理器依赖多级硬件 **TLB** 与 **页表走查缓存（Page Walk Cache / PWC）** 缓存近期翻译及 L2/L1 中间结果以降低该开销。
2. **拆映射先清 PTE 再释放物理页的原因**：若先调用 `kfree` 释放物理页再清 PTE，在并发多核或中断抢占窗口内，其他线程/核可能仍通过旧有效 PTE 或尚未失效的 TLB 缓存写入该物理页，造成已经被分配给其他进程/内核的页面被静默篡改（Use-After-Free 越权写）；或反过来新所有者写入的数据泄露给原进程。因此必须先将 `*pte` 置为无效并刷新 TLB，再归还底层物理页。
3. **`copyin` 与标准库 `memcpy` 的本质区别**：`memcpy` 仅在当前生效的页表下按虚拟地址直接解引用搬运内存，在 S 态若直接对用户传入指针执行 `memcpy`，既无法隔离权限（若开启 `SUM` 或在平坦模式下可读写任意内核与他进程物理页，导致任意地址读写漏洞），又会在遇到未映射用户地址时直接触发内核态 Page Fault Panic；而 `copyin` 以软件方式显式遍历目标用户页表，逐页强制校验 `PTE_V` 与 `PTE_U | PTE_R` 后再经物理映射搬运，并在越界时安全返回 `-1`。

## 7. 验证记录

| 检查项 | 命令 | 结果 |
| --- | --- | --- |
| 学号与 Banner 校验 | `python3 check_expect.py 2024302111379` | 通过 |
| Lab 1 回归 | `make test` | 通过（4 项全绿） |
| Lab 2 回归 | `make test-lab2` | 通过（5 项会话与中断追踪全绿） |
| 页表观测导出 | `make dump` | 通过，输出保存至 `build/pagetable.dump` |
| Lab 3 综合验收 | `make test-lab3` | 通过（内核 selftest、`lab3test`、`badaccess`、`memcap`、`dumppagetable` 重放、`hi` 全绿） |
