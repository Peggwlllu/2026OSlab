#include "course_sid.h"
#include "defs.h"

#ifdef LAB1_PRINTF_TEST
static void
printf_selftest(void)
{
  printf("zero: %d %u 0x%x %ld %lu 0x%lx\n", 0, 0U, 0U, 0L, 0UL, 0UL);
  printf("int: %d %d %d %u 0x%x\n", -1, (-2147483647 - 1),
         2147483647, 4294967295U, 4294967295U);
  printf("long: %ld %ld %lu 0x%lx\n", (-9223372036854775807L - 1),
         9223372036854775807L, 18446744073709551615UL,
         18446744073709551615UL);
  printf("text: [%s] [%s] %c %%\n", "", "hello", 'Z');
  int count = printf("count: %d/%s/0x%x", -42, "ok", 0xabU);
  printf(" -> %d\n", count);

  // Two consecutive strings longer than the boot stack. No large buffer.
  static const char long_string[] =
#define BLOCK "0123456789abcdef"
#define BLOCK256 BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK \
                 BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK BLOCK
#define BLOCK4096 BLOCK256 BLOCK256 BLOCK256 BLOCK256 BLOCK256 BLOCK256 \
                  BLOCK256 BLOCK256 BLOCK256 BLOCK256 BLOCK256 BLOCK256 \
                  BLOCK256 BLOCK256 BLOCK256 BLOCK256
    BLOCK4096 BLOCK4096 BLOCK4096 BLOCK4096;
#undef BLOCK4096
#undef BLOCK256
#undef BLOCK
  printf("long-text: %s%s\n", long_string, long_string);
  printf("PRINTF_TEST_PASS\n");
}
#endif

#ifndef LAB1_ONLY
static volatile int started = 0;

void
panic(const char *msg)
{
  intr_off();
  set_panicked();
  printf("panic: %s\n", msg);
  uartflush();
  for (;;)
    asm volatile("wfi");
}
#endif

void
main(void)
{
#ifdef LAB1_ONLY
  uartinit();
#ifdef LAB1_PRINTF_TEST
  printf_selftest();
#else
  banner_begin();
  printf("OSLAB1 sid=%lu mod97=0x%lx\n", (unsigned long)COURSE_SID,
         (unsigned long)(COURSE_SID % 97));
  banner_end();
#endif
  uartflush();
  for (;;)
    asm volatile("wfi");
#else
  if (cpuid() == 0) {
    uartinit();
    banner_begin();
    printf("OSLAB1 sid=%lu mod97=0x%lx\n", (unsigned long)COURSE_SID,
           (unsigned long)(COURSE_SID % 97));
    banner_end();
    uartflush();

    consoleinit();
    printfinit();
    kinit();
#ifdef LAB3_KERNEL_SELFTEST
    lab3_kernel_selftest();
#endif
    kvminit();
    kvminithart();
    procinit();
    trapinit();
    trapinithart();
    plicinit();
    plicinithart();
    userinit();
    __sync_synchronize();
    started = 1;
  } else {
    while (started == 0)
      ;
    __sync_synchronize();
    kvminithart();
    trapinithart();
    plicinithart();
  }

  scheduler();
#endif
}
