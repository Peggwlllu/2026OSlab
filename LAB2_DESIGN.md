# Lab 2 设计与验收

以 Lab 1 的单 hart 启动和串口输出为基础。学号参数取自 `kernel/course_sid.h`，本机容量为 128 字节，采用字符流，每 3 个 tick 记一个时间片。

## 设计前写下的两个自测

| 用例 | 输入 | 预期 |
| --- | --- | --- |
| 未知系统调用 | 在 Shell 执行课程的 `badecall`，随后再执行 `hi` | 90–99 号调用均返回 -1，打印 `TEST-1 PASS`，Shell 可继续运行子进程 |
| 缓冲区边界 | 空读后输入，多次读写绕回，填满 128 字节并追加字节，分别测试两种模式 | 空读等到数据可读，返回顺序与接收顺序一致，满时丢弃后来的输入，行模式能接收用于提交当前行的换行 |

## 一次 write 往返

```mermaid
sequenceDiagram
    participant U as U 态 sh，用户栈
    participant V as S 态 uservec，刚进入时仍有用户 sp
    participant K as S 态 usertrap，内核栈
    participant R as S 态 userret，切回用户栈
    U->>V: a0=fd, a1=buf, a2=n, a7=SYS_write, ecall
    Note over V: 硬件保存 sepc/scause/sstatus，关闭 SIE<br/>软件经 sscratch 保存 a0，其余通用寄存器写入 trapframe
    V->>K: 从 trapframe 取 kernel_sp/kernel_satp/kernel_trap/kernel_hartid
    Note over K: stvec 指向 kernelvec，保存 sepc 并加 4<br/>检验参数，输出字节，返回值写入 trapframe.a0
    K->>R: 写目标 sepc、SPP=0、SPIE=1、stvec=uservec，a0=0 (Bare SATP)
    R->>U: 恢复 31 个通用寄存器，sret，a0 为调用结果
```

`ecall` 的 `sepc` 指向 4 字节指令本身，系统调用只推进一次。UART 或时钟中断返回原 PC。U 态同步故障打印 `scause/sepc/stval` 后停机。S 态等待期间的中断从 `kernelvec` 进入，在当前内核栈保护寄存器。M 态定时器使用 `mscratch` 保存处理期间用到的寄存器，重新编程 CLINT 并以 SSIP 通知 S 态。

`trapframe` 为 288 字节。共享现场位于物理地址 `0x81000000`，入口用它定位寄存器。每个进程有保存现场的独立副本，只有执行权交接时才交换。原版跳板的固定高虚拟地址和无装载属性的段经构建步骤适配到 Bare，汇编文件和 Lab 1 链接脚本保持课程原版。

## 一次串口接收

```mermaid
flowchart TD
    A[键盘输入送至 UART RX] --> B[UART IER 接收中断]
    B --> C[PLIC 将 UART IRQ 10 转发到 hart 0 的 S 态]
    C --> D[外部中断入口取得 IRQ]
    D --> E[读 UART RHR，CR 归一为 LF]
    E --> F[入队并回显接收成功的字符]
    F --> G[PLIC complete]
    G --> H[读者重查可读字节并填写用户缓冲区]
```

环形缓冲记录头位置、已占字节、可读字节。字符流中的每个新字符立即可读。行模式只提交以 LF 结尾的输入，读到 LF 或达到请求长度即返回。未完成的行预留一个换行位置。满时丢弃新字节，已有顺序保留。单 hart 下，读端在关中断时检查和取数据。空读保持局部中断源使能，关全局中断执行 `wfi`，醒来后短暂打开全局中断让处理程序运行，再复查条件。这允许 UART 和定时器继续响应，等待中的系统调用占用内核执行栈。Lab 4 可将这段等待换成受锁保护的睡眠和唤醒。

## 内嵌装载与最小进程

- UART 输出继续复用 Lab 1 通道。分发采用 `switch` 按课程编号取 `a7`，从 `a0–a2` 解包参数，结果写回 `a0`。无效参数和未实现调用返回 -1。读写缓冲和状态指针经范围检查后在 Bare 地址空间访问。源程序名先有界读入内核栈，再改写用户执行区。
- `_uprog_table` 依次包含地址对、NUL 结尾程序名、对齐后的程序映像。下条从当前数据结束地址向上对齐到 8 字节。用户程序链接到 `0x82000000`，与 64 KiB 物理执行区一致。每次装载先清零执行区覆盖 BSS，复制映像，最后一页作为栈且初始 SP 为 16 字节对齐的区域上界。Lab 3 恢复基址 0 链接、建立用户页表并使用受控内存拷贝。
- 内核装载 `sh` 后直接走 `userret`。两槽分别对应 Shell 和子进程。`fork` 复制执行区及现场，父进程取得子 PID，子进程取得 0。父进程 `wait` 时保存执行区并恢复子进程。子进程 `exec` 替换自己的映像，`exit` 后恢复 Shell 的快照和现场，写回状态及 PID 并释放槽位。地址复用使复制后的用户栈指针仍指向同样的地址。定时器累计 tick 并按宏记账，等待和退出是本实验的两个执行权交接点。
- Bare 延用 Lab 1 的 PMP TOR 配置，S 态和 U 态共享物理访问权限。系统调用范围检查保护内核的代访问接口。独立的硬件地址空间保护留至 Lab 3。
- 课程 Shell 的 `gets` 保留行末字符，`exec` 查名前去掉行末换行。预置 `spin` 持续运行，Shell 按 `wait` 语义等待，测试在独立 QEMU 会话完成后退出。

## 复现

```bash
make -j kernel
make qemu
make test
make test-lab2
```

`make test` 构建停在 Lab 1 阶段的两个测试镜像。`make test-lab2` 检查原始 Banner 前缀、Shell、两个课程测试、两种缓冲语义和 `spin` 期间的 UART 与定时器中断。日志放在 `build/lab2-results/`。
