#ifndef LAB2_H
#define LAB2_H

#include "types.h"
#include "lab2_layout.h"

// Keep all offsets synchronized with the course trampoline.
struct trapframe {
  uint64 kernel_satp;
  uint64 kernel_sp;
  uint64 kernel_trap;
  uint64 epc;
  uint64 kernel_hartid;
  uint64 ra, sp, gp, tp;
  uint64 t0, t1, t2;
  uint64 s0, s1;
  uint64 a0, a1, a2, a3, a4, a5, a6, a7;
  uint64 s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
  uint64 t3, t4, t5, t6;
};

#define LIVE_FRAME ((struct trapframe *)LAB2_TRAPFRAME)

void trapinit(void);
void uartenable_rx(void);
void uartintr(void);
int consoleread(char *buf, int n);

int proc_user_range(uint64 address, uint64 size);
int proc_getpid(void);
int proc_fork(void);
int proc_exec(const char *name);
int proc_wait(uint64 status);
void proc_exit(int status);
void proc_resume(void);
void syscall(struct trapframe *frame);

#endif
