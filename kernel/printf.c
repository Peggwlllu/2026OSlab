#include <stdarg.h>
#include "defs.h"

#ifndef LAB1_ONLY
extern void console_set_panicked(void);
static struct spinlock pr_lock;
static int pr_lock_ready = 0;
static volatile int pr_panicked = 0;

void
printfinit(void)
{
  initlock(&pr_lock, "pr");
  pr_lock_ready = 1;
}

void
set_panicked(void)
{
  pr_panicked = 1;
  console_set_panicked();
}
#endif

static int
print_unsigned(unsigned long value, unsigned int base)
{
  static const char digits[] = "0123456789abcdef";
  char reversed[20];  // ULONG_MAX is 20 decimal digits on RV64.
  int used = 0;
  do {
    reversed[used++] = digits[value % base];
    value /= base;
  } while (value != 0);
  int count = used;
  while (used > 0)
    consoleputc(reversed[--used]);
  return count;
}

static int
print_signed(long value)
{
  unsigned long magnitude = (unsigned long)value;
  int count = 0;
  if (value < 0) {
    consoleputc('-');
    count = 1;
    // Unsigned arithmetic handles LONG_MIN without signed overflow.
    magnitude = 0UL - magnitude;
  }
  return count + print_unsigned(magnitude, 10);
}

int
printf(const char *fmt, ...)
{
#ifndef LAB1_ONLY
  int locking = (pr_lock_ready && !pr_panicked);
  if (locking)
    acquire(&pr_lock);
#endif
  va_list args;
  va_start(args, fmt);
  int count = 0;
  while (*fmt) {
    if (*fmt != '%') {
      consoleputc(*fmt++);
      ++count;
      continue;
    }
    const char *conversion = fmt++;
    int is_long = (*fmt == 'l');
    if (is_long)
      ++fmt;
    char spec = *fmt;
    if (spec)
      ++fmt;

    if (spec == 'd') {
      long value = is_long ? va_arg(args, long) : va_arg(args, int);
      count += print_signed(value);
    } else if (spec == 'u' || spec == 'x') {
      unsigned long value = is_long ? va_arg(args, unsigned long)
                                   : va_arg(args, unsigned int);
      count += print_unsigned(value, spec == 'x' ? 16 : 10);
    } else if (!is_long && spec == 's') {
      const char *s = va_arg(args, const char *);
      if (!s)
        s = "(null)";
      while (*s) {
        consoleputc(*s++);
        ++count;
      }
    } else if (!is_long && spec == 'c') {
      consoleputc((char)va_arg(args, int));
      ++count;
    } else if (!is_long && spec == '%') {
      consoleputc('%');
      ++count;
    } else {
      // Unsupported conversions and a trailing '%' are emitted literally.
      while (conversion < fmt) {
        consoleputc(*conversion++);
        ++count;
      }
    }
  }
  va_end(args);
#ifndef LAB1_ONLY
  if (locking)
    release(&pr_lock);
#endif
  return count;
}
