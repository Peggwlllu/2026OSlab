/* 预置支撑代码（请勿修改） —— 最小 shell(lab2)
 * 与 xv6 原版 sh 的差别:无参数解析、无重定向、无 cd——留待后续实验
 * 逐步实现支撑。它只依赖 fork/exec/wait/read/write 系统调用。
 * exec 的 ABI 是完整 xv6 签名 exec(name, argv); lab2 的内核实现
 * 允许暂时忽略 argv(内嵌程序表里的程序均无参数)——完整参数解析将在 lab5 中完善。
 */
#include "kernel/types.h"
#include "user/user.h"

int main(void) {
  static char buf[64]; // 1. 静态缓冲区：放在全局数据段（.bss）而非用户栈上，用来存放用户输入的命令字符串

  while (1) {          // 2. 无限主循环：Shell 永远不会主动退出，只要命令执行完就继续等待下一条指令
    printf("sh> ");    // 3. 打印提示符：底层调用 write(1, "sh> ", 4) 向控制台输出
    gets(buf, sizeof(buf)); // 4. 读取用户输入：底层循环调用 read(0, ...) 从键盘缓冲区读入字符，直到遇到回车或填满 64 字节（并去掉末尾的换行符，补上 '\0'）
    
    if (buf[0] == '\0') // 5. 空输入过滤：如果用户直接敲了回车，什么都不做，直接进入下一轮循环重新打印 "sh> "
      continue;

    int pid = fork();  // 6. 创建子进程：将当前 Shell 进程完整复制出一份一模一样的子进程
    if (pid < 0) {     // 7. 容错处理：如果系统进程表满了（NPROC 耗尽）或物理内存不足，fork 失败，打印提示后继续循环
      printf("fork failed\n");
      continue;
    }
    
    if (pid == 0) {    // 8. 子进程分支（fork 在子进程中返回 0）
      char *argv[] = { buf, 0 }; // 构造最简参数数组（lab2 暂不支持带空格的命令参数，只传程序名本身）
      exec(buf, argv); // 9. 变身（加载新程序）：用 buf 指定的程序（如 "hi"）彻底替换当前子进程的内存空间并从头运行
      
      // 10. 兜底错误处理：如果 exec 成功，子进程已经变成了新程序，永远不会执行到这里；
      // 只有当输入的命令不存在（比如在 _uprog_table 里找不到）时，exec 才会返回并执行下面两行：
      printf("exec %s failed\n", buf);
      exit(1);         // 子进程必须退出！否则会变成两个 Shell 同时抢键盘输入
    }
    
    wait(0);           // 11. 父进程分支（fork 在父进程中返回子进程 PID）：Shell 挂起阻塞，等待子进程调用 exit() 结束，并回收其资源
  }
}