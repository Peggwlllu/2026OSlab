#ifndef LAB1_DEFS_H
#define LAB1_DEFS_H

void start(void) __attribute__((noreturn));
void main(void) __attribute__((noreturn));
void machine_trap(void);
void supervisor_trap(void);
void timerinit(void);
void lab2boot(void) __attribute__((noreturn));

/* Early boot: single hart, interrupts disabled, non-reentrant. */
void uartinit(void);
void uartputc_sync(char c);
void uartflush(void);
void consoleputc(char c);
void banner_begin(void);
void banner_end(void);
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
