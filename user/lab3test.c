#include "kernel/types.h"
#include "user/user.h"

static volatile char sink;

int
main(void)
{
  // Self-test 1: Guard page below the user stack must trap and kill child.
  int pid = fork();
  if (pid < 0) {
    printf("SELFTEST-1 FAIL: fork failed\n");
    exit(1);
  }
  if (pid == 0) {
    volatile char local = 0;
    volatile char *guard = (volatile char *)(((uint64)&local & ~0xfffUL) - 8);
    sink = *guard;
    printf("SELFTEST-1 FAIL: guard read survived (%d)\n", sink);
    exit(0);
  }
  int st = 0;
  wait(&st);
  if (st != 0) {
    printf("SELFTEST-1 PASS: guard page fault terminated child (status=%d)\n", st);
  } else {
    printf("SELFTEST-1 FAIL: child survived guard access\n");
    exit(1);
  }

  // Self-test 2: Cross-page-boundary copyin/copyout and kernel permission guards.
  char *p = sbrk(2 * 4096);
  if (p == (char *)-1 || p == 0) {
    printf("SELFTEST-2 FAIL: sbrk(8192) failed\n");
    exit(1);
  }

  const char msg[] = "CROSSPAGE_0123456789_ABCDEFGHIJK"; // 32 bytes
  char *cross = p + 4080; // 16 bytes in page 0 + 16 bytes in page 1
  for (int i = 0; i < 32; i++)
    cross[i] = msg[i];

  int nw = write(1, cross, 32);
  write(1, "\n", 1);
  if (nw != 32) {
    printf("SELFTEST-2 FAIL: cross-page write returned %d\n", nw);
    exit(1);
  }

  if (write(1, (void *)0x3fffffe000UL, 16) != -1) {
    printf("SELFTEST-2 FAIL: write from TRAPFRAME was not rejected\n");
    exit(1);
  }
  if (read(0, (void *)0x0, 4) != -1) {
    printf("SELFTEST-2 FAIL: read into read-only code page was not rejected\n");
    exit(1);
  }
  if (sbrk(-2 * 4096) == (char *)-1) {
    printf("SELFTEST-2 FAIL: sbrk shrink failed\n");
    exit(1);
  }

  printf("SELFTEST-2 PASS: cross-page copyin/copyout intact\n");
  exit(0);
}
