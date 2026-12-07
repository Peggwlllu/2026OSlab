#include "lab2.h"
#include "defs.h"
#include "param.h"
#include "syscall.h"

static int
sys_read(int fd, uint64 address, int n)
{
  if (fd != 0 || n < 0)
    return -1;
  if (n == 0)
    return 0;
  if (!proc_user_range(address, n))
    return -1;
  return consoleread((char *)address, n);
}

static int
sys_write(int fd, uint64 address, int n)
{
  if ((fd != 1 && fd != 2) || n < 0)
    return -1;
  if (n == 0)
    return 0;
  if (!proc_user_range(address, n))
    return -1;

  const char *buf = (const char *)address;
  for (int i = 0; i < n; i++)
    consoleputc(buf[i]);
  return n;
}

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
argstr(uint64 address, char *buf, uint capacity)
{
  if (!proc_user_range(address, 1))
    return -1;

  const char *source = (const char *)address;
  for (uint i = 0; i < capacity && i < LAB2_USER_TOP - address; i++) {
    buf[i] = source[i];
    if (buf[i] == '\0')
      return i;
  }
  return -1;
}

static int
sys_exec(uint64 address)
{
  char name[MAXPATH];
  int length = argstr(address, name, sizeof(name));
  if (length < 0)
    return -1;
  // The supplied gets() retains a terminal newline.
  if (length > 0 && (name[length - 1] == '\n' || name[length - 1] == '\r'))
    name[length - 1] = '\0';
  return proc_exec(name);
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
    result = sys_exec(argaddr(frame, 0));  // argv is unused in Lab 2.
    break;
  case SYS_wait:
    result = proc_wait(argaddr(frame, 0));
    break;
  case SYS_exit:
    proc_exit(argint(frame, 0));
    result = 0;
    break;
  }
  frame->a0 = result;
}
