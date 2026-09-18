# Lab1 设计笔记与验收说明

学号：2024302111379。本文在实现前确定启动步骤、接口和边界，验证记录在测试完成后补充。

## 1. 上电、加载地址与启动时序

QEMU virt 的复位 PC 位于 0x1000 的启动 ROM。`-bios none` 不加载 OpenSBI 等固件，
但 QEMU 自带的复位跳板仍存在；跳板把控制权交给以 M 态运行的内核。
0x80000000 是 virt 的 RAM 起点，0x0 不是本实验可用 RAM。
链接地址 VMA 是代码引用符号时使用的地址；加载地址 LMA 是镜像实际放置的位置。
本实验 ELF 的 LOAD 段使二者一致，不能把链接地址任意改为 0。

```mermaid
flowchart TD
    A[复位 ROM: PC=0x1000, M 态] --> B[内核 _entry: 0x80000000]
    B --> C[关闭 mstatus.MIE 和 mie; 设置对齐的 mtvec]
    C --> D{mhartid 是否为 0}
    D -->|否| E[M 态 park: wfi + 跳回, 不使用栈]
    D -->|是| F[逐字节清零 BSS, 包括内核栈]
    F --> G[sp=boot_stack_top, 16 字节对齐; call start]
    G --> H[M 态: satp=0, PMP 授权, 设置 stvec 和 delegation]
    H --> I[mstatus.MPP=S, 中断关闭, mepc=main]
    I --> J[mret: 进入 S 态 main]
    J --> K[初始化 UART, 输出 banner, 校验和, 空转]
```

只有 hart 0 可以使用共享栈和输出状态；从核必须在清 BSS、建栈前 park，
否则会互相覆盖栈和串口数据。全程不启用中断，不实现输入、定时器或调度。

## 2. 内存与栈

```text
0x00001000  QEMU 启动 ROM（M 态复位跳板）
0x02000000  CLINT（本实验不启用）
0x0c000000  PLIC（本实验不启用）
0x10000000  UART0 MMIO
0x80000000  .text: _entry / 陷阱停驻入口 / C 函数
            .rodata: 字符串和格式化数字表
            .data: 已初始化数据（若存在）
__bss_start .bss: boot_stack[LAB1_STACK_KB * 1024]、输出状态等
            栈底 boot_stack → 12 KB → boot_stack_top（sp 初值，向下增长）
__bss_end   BSS 结束
kernel_end  镜像结束；后续实验可从这里开始分配内存
0x88000000  memlayout.h 中定义的 PHYSTOP
```

`LAB1_STACK_KB=12=4*(1+COURSE_SID%3)`；容量为 12288 字节。
栈定义和顶部符号均在汇编中，不另行硬编码顶部偏移，满足 RISC-V ABI 的 16 字节对齐。
清 BSS 在设置 sp 和调用 C 函数之前完成，防止清掉活动调用帧。

预置链接脚本只有 `SECTIONS`，没有 `MEMORY`。前者安排输入段的归属与位置；
后者可以声明内存区域的起点和长度并约束段分配。本实验无需增加 MEMORY。
通过追加的 `kernel/bss.ld` 使用 `ADDR(.bss)` 和 `SIZEOF(.bss)` 导出清零边界，
保持课程链接脚本不变。实际工具链 GNU ld 2.35.1 的 `--defsym` 不接受这些函数表达式，
因此采用只定义符号、不改变段布局的补充脚本。
编译禁用小数据寻址和链接松弛，避免启动时依赖未初始化的 gp。

## 3. 汇编逐条设计

| 指令或伪指令 | 真实意图 |
| --- | --- |
| `csrci mstatus, 8` | 第一条指令清 MIE；陷阱环境和栈未就绪时不能处理中断。 |
| `csrw mie, zero` | 清各类机器中断使能位。 |
| `la t0, machine_trap` | 用 PC 相对寻址取得 M 态停驻入口。 |
| `csrw mtvec, t0` | 安装直接模式陷阱向量；目标四字节对齐，低两位为 0。 |
| `csrr t0, mhartid` | 读取当前 hart 编号。 |
| `bnez t0, park` | 非零 hart 不接触共享内存和栈。 |
| `la t0, __bss_start` | 取得清零区间起点。 |
| `la t1, __bss_end` | 取得清零区间的排他终点。 |
| `bgeu t0, t1, ...` | 清零前检查边界，允许空区间，不越界。 |
| `sb zero, 0(t0)` | 清当前字节，避免尾部长度或对齐假设。 |
| `addi t0, t0, 1` | 移到下一字节。 |
| `j ...` | 返回边界检查。 |
| `la sp, boot_stack_top` | 将 sp 设为栈的高地址端。 |
| `call start` | 保存返回地址到 ra，并进入 M 态 C 函数。 |
| `j park` | 防御性处理意外返回；正常路径通过 mret 进入 main。 |
| `wfi` | 从核或陷阱入口等待，降低宿主 CPU 占用。 |
| `j park` / `j machine_trap` / `j supervisor_trap` | 即使 wfi 返回也不继续执行其他代码。 |

`.balign 4` 是对齐指令，不是 CPU 指令；放在陷阱标号之前。
`.balign 16` 对齐栈底；`.space LAB1_STACK_KB * 1024` 在 BSS 中保留栈。
`.option norelax` 防止地址装载被松弛为依赖 gp 的指令。

## 4. M → S 配置清单

1. MIE、MPIE、SIE、SPIE 和各中断使能保持清零；清 MPRV，防止 M 态数据访问使用意外权限。
2. 选择 `satp=0`（Bare），执行 `sfence.vma`；无需分配页表，RAM 与 UART 直接按物理地址访问。
   恒等映射同样可以工作，但会引入本实验不需要的建表、权限与页表切换步骤。
3. `w_pmpaddr0(0x3fffffffffffffull)`、`w_pmpcfg0(0xf)` 授权 S 态取指和访存。
4. 安装四字节对齐的 stvec；`medeleg=0xffff`、`mideleg=0xffff` 委托硬件支持的低位异常和中断，
   硬件不支持的位保持为 0。委托不等于开启中断，mie、sie 仍为 0。
5. `mstatus.MPP=S`，`mepc=main`，`tp=0`，执行 `mret`；main 不返回。

上述 MPIE 清零是 mret 前的状态。mret 将原 MPIE 复制到 MIE（仍为 0），
同时把 MPIE 置 1；因此进入 main 后观察到 MPIE=1 是正常的，不代表中断已开启。

**说明书勘误**：0xf 的 R/W/X 位均为 1，A[4:3]=01 表示 **TOR**，L=0；
NAPOT 的 A 应为 11。第 0 项 TOR 下界为 0，上界由 pmpaddr0 左移两位得到，
此处覆盖实验使用的 RAM 和 MMIO。沿用课程给出的数值，修正模式解释。
删除 PMP 授权后，S 态第一条取指可能产生 instruction access fault（cause=1）。
本实现已委托该异常；若陷阱入口也不可取指，会继续报错，因此不能仅凭黑屏判断 UART 故障。

mtvec/stvec 的低两位表示模式，直接模式基址必须四字节对齐。
对不支持的写入，WARL 寄存器行为应以实现为准，不能普遍假定为“整次写入必然忽略”。
mepc 的指令对齐要求随 ISA 的 IALIGN 而定，本实验 rv64gc 支持压缩指令，C 函数入口由工具链保证对齐。

## 5. 串口、协议与 printf 接口

`uartinit()` 关闭 UART 中断，设置 8N1、波特率除数 3、FIFO，并使 DLAB 回到 0。
`uartputc_sync(char c)` 通过 volatile 8 位 MMIO 访问 `UART0=0x10000000`，
忙等 LSR（偏移 5）的 THRE（bit 5）后写 THR（偏移 0）。启动期间不设超时，不接收字符。
硬件写入后按实际发射字节计数，每 `16+COURSE_SID%16=19` 字节执行 1000 次 volatile asm nop。
1000 是用户确认的本项目默认值，说明书只给出节流周期；修饰符和校验和也计入节流字节数。
结束时 `uartflush()` 等待 LSR.TEMT（bit 6），确保发射器排空。

`consoleputc()` 包装硬件发射；`banner_begin()` / `banner_end()` 控制协议作用范围：
协议 0 直接输出；协议 1 在每个字节（含 LF）后加点；协议 2 对正文的无符号字节求和，
正文结束后输出十进制 `[chk=...]`。先结束校验累计再输出尾段，避免把校验和本身算进去。
单核单上下文调用，接口不支持并发或重入。不做 LF → CRLF 转换。

`int printf(const char *fmt, ...)` 返回正文字符数（不含协议添加的字节）。
支持 `%d/%u/%x`（int/unsigned int）、`%ld/%lu/%lx`（long/unsigned long）、`%s/%c/%%`。
十六进制小写、无前导零，零输出 `0`；需要前缀时使用 `0x%x`。
负数先转换到无符号域，再以无符号减法计算绝对值，避免 INT_MIN/LONG_MIN 溢出。
数字逆序缓冲区固定 20 字节，可容纳 RV64 unsigned long 十进制最大值。
空字符串不产生字符，NULL 字符串输出 `(null)`；未知转换按原样输出且不取参数，末尾孤立 `%` 原样输出。
不支持浮点、宽度、精度及其他长度修饰符。字符串流式输出，无固定长度截断。

默认输出的精确字节为：

```python
b'OSLAB1 sid=2024302111379 mod97=0x48\n[chk=2301]'
```

正文包含一个 LF，ASCII 字节和为 2301；尾部 `]` 后没有换行。
学号、mod97、协议、栈和周期均从 course_sid.h 推导。

## 6. 验证方法与交付

```sh
make
make qemu
# 退出 QEMU：Ctrl-a，然后 x
python3 check_expect.py 2024302111379
make test
```

`make test` 的独立构建启用 `LAB1_PRINTF_TEST`，测试逻辑直接运行在内核中；
测试对象和 ELF 放在 build/lab1-test，不覆盖默认镜像。
验证脚本独立计算预期结果，将串口、QEMU 诊断和 `-d int` 日志分开。
覆盖默认精确输出、零/负数/整数边界/空字符串/连续长字符串、多次冷启动、QMP 复位及多核 park。
ELF 检查确认入口 0x80000000、栈容量和对齐、BSS 边界、无未解析符号。
异常日志必须为空，超时、输出多余或少字节都算失败。

实测环境：QEMU 6.2.0、GNU binutils 2.35.1；`make test` 全部通过。

| 检查 | 实际结果 |
| --- | --- |
| 默认与测试镜像编译 | `-Wall -Werror` 通过，无入口缺失或链接警告 |
| 课程形状校验 | `python3 check_expect.py 2024302111379` 通过 |
| 默认串口输出 | 46 字节，与期望文件及脚本独立计算结果完全一致 |
| 冷启动与 QMP 复位 | 两次独立启动输出相同；同一实例复位后再次输出相同的 46 字节 |
| 四核启动与复位 | 每轮只输出一份 banner，其余 hart 停驻 |
| printf 边界 | 33005 字节完全一致；含连续两个各 16384 字节字符串，复位后重复通过 |
| 异常与诊断 | 所有运行的 `-d int` 日志和 QEMU stderr 均为空 |
| ELF 与反汇编 | 入口 0x80000000，陷阱入口四字节对齐；无未解析符号；节流循环保留 nop |

当前默认镜像的栈范围为 `[0x800004c0, 0x800034c0)`，初始 sp=0x800034c0，
BSS 结束与 kernel_end 均为 0x800034d0。函数和常量变化会移动这些地址，
实现使用符号而不依赖上述实测地址。
运行结束后寄存器快照中 satp=0、mie=0、mcause=scause=0，mepc 指向 main。
原始串口数据、异常日志和寄存器快照可在 `build/lab1-results/` 查看，运行测试会重新生成。

本次交付工作区代码与文档，不自动提交或创建标签；原有用户改动保持原状。
验收前应逐条理解本笔记与汇编，现场口头问答和 lab0 图纸抽查仍需本人准备。

## 7. 阅读依据

- [xv6 book](https://pdos.csail.mit.edu/6.1810/2025/xv6/book-riscv-rev5.pdf)：第 2 章系统组织、第 3 章开头。
- [RISC-V 官方特权级规范](https://docs.riscv.org/reference/isa/_attachments/riscv-privileged.pdf)：mstatus、mepc、mret、satp、PMP。
- [GNU ld SECTIONS](https://sourceware.org/binutils/docs/ld/SECTIONS.html) 与 [MEMORY](https://sourceware.org/binutils/docs/ld/MEMORY.html)。
- [xv6 start.c](https://github.com/mit-pdos/xv6-riscv/blob/riscv/kernel/start.c)：参考 M→S 流程；本实验不引入其定时器及较新扩展的配置。
- 本学号基线及《lab1-实验说明书-学生版.docx》；接口与验收参数以课程文件为准。
