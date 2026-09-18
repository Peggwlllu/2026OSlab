#include "types.h"
#include "memlayout.h"
#include "course_sid.h"
#include "defs.h"

#define UART_REG(offset) (*(volatile uchar *)(UART0 + (offset)))
#define THR 0
#define IER 1
#define FCR 2
#define LCR 3
#define LSR 5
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
  UART_REG(IER) = 0x00;  // Polling only: no UART interrupts.
  UART_REG(LCR) = 0x80;  // DLAB=1: offsets 0 and 1 become divisor latches.
  UART_REG(0) = 3;       // 38400 baud with the standard 1.8432 MHz clock.
  UART_REG(1) = 0;
  UART_REG(LCR) = 0x03;  // Restore THR/IER access and 8N1.
  UART_REG(FCR) = 0x07;  // Enable FIFO and clear both queues.
}

void
uartputc_sync(char c)
{
  while ((UART_REG(LSR) & LSR_THRE) == 0)
    ;
  UART_REG(THR) = (uchar)c;

  // Count physical bytes, including protocol punctuation and checksum.
  if (++emitted == THROTTLE_PERIOD) {
    emitted = 0;
    for (unsigned int i = 0; i < THROTTLE_NOPS; ++i)
      asm volatile("nop");
  }
}

void
uartflush(void)
{
  while ((UART_REG(LSR) & LSR_TEMT) == 0)
    ;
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
