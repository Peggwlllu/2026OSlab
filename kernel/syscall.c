#include "types.h"
#include "param.h"
#include "riscv.h"
#include "syscall.h"
#include "defs.h"

static uint64
argaddr(const struct trapframe *frame, int index)
{
  const uint64 args[] = {frame->a0, frame->a1, frame->a2};
  return args[index];
}

static int
argint(const struct trapframe *frame, int index)
{
  return (int)argaddr(frame, index);
}

static int
argstr(pagetable_t pagetable, uint64 address, char *buf, uint capacity)
{
  return copyinstr(pagetable, buf, address, capacity);
}

static int
sys_read(int fd, uint64 address, int n)
{
  if (fd != 0 || n < 0)
    return -1;
  if (n == 0)
    return 0;
  struct proc *p = myproc();
  if (uvm_check_access(p->pagetable, address, (uint64)n,
                       PTE_V | PTE_U | PTE_W) != 0)
    return -1;
  return consoleread(p->pagetable, address, n);
}

static int
sys_write(int fd, uint64 address, int n)
{
  if ((fd != 1 && fd != 2) || n < 0)
    return -1;
  if (n == 0)
    return 0;

  struct proc *p = myproc();
  if (uvm_check_access(p->pagetable, address, (uint64)n,
                       PTE_V | PTE_U | PTE_R) != 0)
    return -1;

  char kbuf[128];
  int total = 0;
  while (total < n) {
    int chunk = n - total;
    if (chunk > (int)sizeof(kbuf))
      chunk = (int)sizeof(kbuf);
    if (copyin(p->pagetable, kbuf, address + (uint64)total, (uint64)chunk) < 0)
      return -1;
    for (int i = 0; i < chunk; i++)
      consoleputc(kbuf[i]);
    total += chunk;
  }
  return total;
}

static int
sys_exec(uint64 address)
{
  char name[MAXPATH];
  int length = argstr(myproc()->pagetable, address, name, sizeof(name));
  if (length < 0)
    return -1;
  if (length > 0 && (name[length - 1] == '\n' || name[length - 1] == '\r'))
    name[length - 1] = '\0';
  return proc_exec(name);
}

static uint64
sys_uptime(void)
{
  acquire(&tickslock);
  uint x = ticks;
  release(&tickslock);
  return x;
}

void
syscall(struct trapframe *frame)
{
  long result = -1;
  switch (frame->a7) {
  case SYS_getpid:
    result = proc_getpid();
    break;
  case SYS_read:
    result = sys_read(argint(frame, 0), argaddr(frame, 1), argint(frame, 2));
    break;
  case SYS_write:
    result = sys_write(argint(frame, 0), argaddr(frame, 1), argint(frame, 2));
    break;
  case SYS_fork:
    result = proc_fork();
    break;
  case SYS_exec:
    result = sys_exec(argaddr(frame, 0));
    break;
  case SYS_wait:
    result = proc_wait(argaddr(frame, 0));
    break;
  case SYS_kill:
    result = proc_kill(argint(frame, 0));
    break;
  case SYS_sbrk:
    result = (long)proc_sbrk(argint(frame, 0), argint(frame, 1));
    break;
  case SYS_pause:
    result = proc_pause(argint(frame, 0));
    break;
  case SYS_uptime:
    result = (long)sys_uptime();
    break;
  case SYS_exit:
    proc_exit(argint(frame, 0));
    break;
  case SYS_schedstat:
    result = proc_schedstat(argint(frame, 0), argaddr(frame, 1), argaddr(frame, 2));
    break;
  case SYS_time_rdtime:
    result = (long)r_time();
    break;
  case SYS_setickets:
    result = proc_setickets(argint(frame, 0));
    break;
  case SYS_dumppagetable:
    result = proc_dump_pagetable(argint(frame, 0));
    break;
  }
  frame->a0 = (uint64)result;
}
