#ifndef KERNEL_DEFS_H
#define KERNEL_DEFS_H

#include "memlayout.h"
#include "param.h"

// QEMU virt CLINT timer registers (10 MHz timebase).
#define CLINT_MTIMECMP(hart) (CLINT_BASE + 0x4000 + 8 * (hart))
#define CLINT_MTIME          (CLINT_BASE + 0xbff8)
#define TIMER_INTERVAL       1000000

// Custom observation syscall number (outside 1..25 and 90..99).
#define SYS_dumppagetable 26

#ifndef __ASSEMBLER__

#include "types.h"
#include "riscv.h"
#include "spinlock.h"

struct context {
  uint64 ra;
  uint64 sp;

  // callee-saved
  uint64 s0;
  uint64 s1;
  uint64 s2;
  uint64 s3;
  uint64 s4;
  uint64 s5;
  uint64 s6;
  uint64 s7;
  uint64 s8;
  uint64 s9;
  uint64 s10;
  uint64 s11;
};

struct cpu {
  struct proc *proc;
  struct context context;
  int noff;
  int intena;
  int rr_idx;
};

// Keep all offsets synchronized with kernel/trampoline.S.
struct trapframe {
  /*   0 */ uint64 kernel_satp;
  /*   8 */ uint64 kernel_sp;
  /*  16 */ uint64 kernel_trap;
  /*  24 */ uint64 epc;
  /*  32 */ uint64 kernel_hartid;
  /*  40 */ uint64 ra;
  /*  48 */ uint64 sp;
  /*  56 */ uint64 gp;
  /*  64 */ uint64 tp;
  /*  72 */ uint64 t0;
  /*  80 */ uint64 t1;
  /*  88 */ uint64 t2;
  /*  96 */ uint64 s0;
  /* 104 */ uint64 s1;
  /* 112 */ uint64 a0;
  /* 120 */ uint64 a1;
  /* 128 */ uint64 a2;
  /* 136 */ uint64 a3;
  /* 144 */ uint64 a4;
  /* 152 */ uint64 a5;
  /* 160 */ uint64 a6;
  /* 168 */ uint64 a7;
  /* 176 */ uint64 s2;
  /* 184 */ uint64 s3;
  /* 192 */ uint64 s4;
  /* 200 */ uint64 s5;
  /* 208 */ uint64 s6;
  /* 216 */ uint64 s7;
  /* 224 */ uint64 s8;
  /* 232 */ uint64 s9;
  /* 240 */ uint64 s10;
  /* 248 */ uint64 s11;
  /* 256 */ uint64 t3;
  /* 264 */ uint64 t4;
  /* 272 */ uint64 t5;
  /* 280 */ uint64 t6;
};

enum procstate { UNUSED, USED, SLEEPING, RUNNABLE, RUNNING, ZOMBIE };

struct proc {
  struct spinlock lock;

  // Protected by p->lock:
  enum procstate state;
  void *chan;
  int killed;
  int xstate;
  int pid;
  int cpu_ticks;
  int last_slice_ticks;
  int tickets;
  int base_prio;
  int eff_prio;
  int wait_ticks;

  // Protected by global wait_lock:
  struct proc *parent;

  // Private to the process (or immutable after allocation):
  uint64 kstack;
  uint64 sz;
  uint64 heap_base;
  pagetable_t pagetable;
  struct trapframe *trapframe;
  struct context context;
  char name[16];
};

// entry.S / start.c / main.c
void start(void) __attribute__((noreturn));
void main(void) __attribute__((noreturn));
void machine_trap(void);
void supervisor_trap(void);
void panic(const char *msg) __attribute__((noreturn));

// spinlock.c
void initlock(struct spinlock *lk, char *name);
void acquire(struct spinlock *lk);
void release(struct spinlock *lk);
int holding(struct spinlock *lk);
void push_off(void);
void pop_off(void);

// console.c
void consoleinit(void);
void uartinit(void);
void uartputc_sync(char c);
void uartflush(void);
void consoleputc(char c);
void banner_begin(void);
void banner_end(void);
void uartenable_rx(void);
void uartintr(void);
int consoleread(pagetable_t pagetable, uint64 dstva, int n);

// printf.c
void printfinit(void);
void set_panicked(void);
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// kalloc.c
void kinit(void);
void *kalloc(void);
void kfree(void *pa);
uint64 kalloc_free_pages(void);
uint64 kalloc_cap_pages(void);
uint64 kalloc_pa_start(void);
uint64 kalloc_pa_end(void);

// vm.c
void kvminit(void);
void kvminithart(void);
pte_t *walk(pagetable_t pagetable, uint64 va, int alloc);
int mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm);
void uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free, int allow_holes);
pagetable_t uvmcreate(void);
uint64 uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm);
uint64 uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz);
void uvmfree(pagetable_t pagetable, uint64 sz);
int uvmcopy(pagetable_t old, pagetable_t new, uint64 sz);
void freewalk(pagetable_t pagetable);
int copyout(pagetable_t pagetable, uint64 dstva, const char *src, uint64 len);
int copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len);
int copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max);
int uvm_check_access(pagetable_t pagetable, uint64 va, uint64 len, int req_flags);
void dump_pagetable(pagetable_t pagetable);
void memset_bytes(void *dst, int c, uint64 n);
void memmove_bytes(void *dst, const void *src, uint64 n);

// proc.c
int cpuid(void);
struct cpu *mycpu(void);
struct proc *myproc(void);
void procinit(void);
void proc_mapstacks(pagetable_t kpgtbl);
pagetable_t proc_pagetable(struct proc *p);
void proc_freepagetable(pagetable_t pagetable, uint64 sz);
void userinit(void);
void scheduler(void) __attribute__((noreturn));
void sched(void);
void yield(void);
void sleep(void *chan, struct spinlock *lk);
void wakeup(void *chan);
int proc_getpid(void);
int proc_fork(void);
int proc_exec(const char *name);
int proc_wait(uint64 status_va);
void proc_exit(int status) __attribute__((noreturn));
uint64 proc_sbrk(int n, int policy);
int proc_pause(int n);
int proc_kill(int pid);
int proc_killed(struct proc *p);
int proc_schedstat(int pid, uint64 cpu_va, uint64 slice_va);
int proc_setickets(int tickets);
void proc_on_tick(void);
int proc_dump_pagetable(int pid);

// trap.c
extern struct spinlock tickslock;
extern uint ticks;
void timerinit(void);
void trapinit(void);
void trapinithart(void);
void plicinit(void);
void plicinithart(void);
void usertrapret(void) __attribute__((noreturn));
uint64 usertrap(void);
void kerneltrap(void);

// swtch.S
void swtch(struct context *old, struct context *new);

// syscall.c
void syscall(struct trapframe *frame);

#ifdef LAB3_KERNEL_SELFTEST
void lab3_kernel_selftest(void);
#endif

#endif // __ASSEMBLER__

#endif // KERNEL_DEFS_H
