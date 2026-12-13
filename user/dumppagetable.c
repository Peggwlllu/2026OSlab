#include "kernel/types.h"
#include "user/user.h"

#define SYS_dumppagetable 23

static int
dumppagetable_raw(int pid)
{
  int ret;
  asm volatile("mv a7, %1\n"
               "mv a0, %2\n"
               "ecall\n"
               "mv %0, a0"
               : "=r"(ret)
               : "r"(SYS_dumppagetable), "r"(pid)
               : "a7", "a0", "memory");
  return ret;
}

int
main(void)
{
  if (dumppagetable_raw(1) < 0)
    dumppagetable_raw(0);
  exit(0);
}
