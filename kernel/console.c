#include "types.h"
#include "memlayout.h"
#include "course_sid.h"
#include "defs.h"

#ifndef LAB1_ONLY
#include "console_input.h"
#include "riscv.h"
#ifdef LAB2_TEST_LINE_MODE
#define INPUT_SEMANTICS 0
#else
#define INPUT_SEMANTICS LAB2_BUF_SEMANTICS
#endif
_Static_assert(INPUT_SEMANTICS == 0 || INPUT_SEMANTICS == 1, "input mode");
static struct console_input input;
static struct spinlock cons_lock;
static struct spinlock uart_tx_lock;
static int cons_locks_ready = 0;
static volatile int uart_panicked = 0;
#endif

#define UART_REG(offset) (*(volatile uchar *)(UART0 + (offset)))
#define THR 0
#define RHR 0
#define IER 1
#define FCR 2
#define LCR 3
#define LSR 5
#define IER_RX_ENABLE (1 << 0)
#define LSR_RX_READY (1 << 0)
#define LSR_THRE (1 << 5)
#define LSR_TEMT (1 << 6)
#define THROTTLE_PERIOD (16 + COURSE_SID % 16)
#define THROTTLE_NOPS 1000

static unsigned int emitted;
static int banner_active;
static unsigned long checksum;

void
uartinit(void)
{
  UART_REG(LCR) = 0x03;  // DLAB=0; 8 data bits, no parity, 1 stop bit.
  UART_REG(IER) = 0x00;  // Enable RX only after the interrupt vectors are ready.
  UART_REG(LCR) = 0x80;  // DLAB=1: offsets 0 and 1 become divisor latches.
  UART_REG(0) = 3;       // 38400 baud with the standard 1.8432 MHz clock.
  UART_REG(1) = 0;
  UART_REG(LCR) = 0x03;  // Restore THR/IER access and 8N1.
  UART_REG(FCR) = 0x07;  // Enable FIFO and clear both queues.
}

void
uartputc_sync(char c)
{
#ifndef LAB1_ONLY
  int use_lock = (cons_locks_ready && !uart_panicked);
  if (use_lock)
    acquire(&uart_tx_lock);
#endif
  while ((UART_REG(LSR) & LSR_THRE) == 0)
    ;
  UART_REG(THR) = (uchar)c;

  // Count physical bytes, including protocol punctuation and checksum.
  if (++emitted == THROTTLE_PERIOD) {
    emitted = 0;
    for (unsigned int i = 0; i < THROTTLE_NOPS; ++i)
      asm volatile("nop");
  }
#ifndef LAB1_ONLY
  if (use_lock)
    release(&uart_tx_lock);
#endif
}

void
uartflush(void)
{
#ifndef LAB1_ONLY
  int use_lock = (cons_locks_ready && !uart_panicked);
  if (use_lock)
    acquire(&uart_tx_lock);
#endif
  while ((UART_REG(LSR) & LSR_TEMT) == 0)
    ;
#ifndef LAB1_ONLY
  if (use_lock)
    release(&uart_tx_lock);
#endif
}

void
consoleputc(char c)
{
  uartputc_sync(c);
  if (!banner_active)
    return;
#if LAB1_BANNER_PROTOCOL == 1
  uartputc_sync('.');
#elif LAB1_BANNER_PROTOCOL == 2
  checksum += (uchar)c;
#elif LAB1_BANNER_PROTOCOL != 0
#error Unsupported LAB1_BANNER_PROTOCOL
#endif
}

void
banner_begin(void)
{
  checksum = 0;
  banner_active = 1;
}

void
banner_end(void)
{
  banner_active = 0;
#if LAB1_BANNER_PROTOCOL == 2
  // The checksum is the final segment and does not checksum itself.
  printf("[chk=%lu]", checksum);
#endif
}

#ifndef LAB1_ONLY
void
consoleinit(void)
{
  initlock(&cons_lock, "cons");
  initlock(&uart_tx_lock, "uart_tx");
  cons_locks_ready = 1;
}

void
console_set_panicked(void)
{
  uart_panicked = 1;
}

void
uartenable_rx(void)
{
  UART_REG(IER) = IER_RX_ENABLE;
}

void
uartintr(void)
{
  acquire(&cons_lock);
  int got = 0;
  while (UART_REG(LSR) & LSR_RX_READY) {
    char c = UART_REG(RHR);
    if (c == '\r')
      c = '\n';
    if (console_input_put(&input, c, INPUT_SEMANTICS)) {
      consoleputc(c);
      got = 1;
    }
  }
  if (got)
    wakeup(&input);
  release(&cons_lock);
}

int
consoleread(pagetable_t pagetable, uint64 dstva, int n)
{
  char kbuf[LAB2_BUF_SIZE];
  int want = n;
  if (want > (int)sizeof(kbuf))
    want = (int)sizeof(kbuf);

  acquire(&cons_lock);
  int copied;
  while ((copied = console_input_read(&input, kbuf, want, INPUT_SEMANTICS)) == 0) {
    if (proc_killed(myproc())) {
      release(&cons_lock);
      return -1;
    }
    sleep(&input, &cons_lock);
  }
  release(&cons_lock);

  if (copyout(pagetable, dstva, kbuf, (uint64)copied) < 0)
    return -1;
  return copied;
}
#endif
