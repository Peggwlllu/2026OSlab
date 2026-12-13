#include <stddef.h>
#include "types.h"
#include "course_sid.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"

#define IRQ_FLAG                (1UL << 63)
#define IRQ_SUPERVISOR_SOFTWARE (IRQ_FLAG | 1)
#define IRQ_SUPERVISOR_EXTERNAL (IRQ_FLAG | 9)
#define S_SOFTWARE_IRQ          (1UL << 1)
#define M_TIMER_IRQ             (1UL << 7)
#define USER_ECALL              8

#define FRAME_OFFSET(field, offset) \
  _Static_assert(offsetof(struct trapframe, field) == offset, #field " offset")
FRAME_OFFSET(kernel_satp, 0); FRAME_OFFSET(kernel_sp, 8);
FRAME_OFFSET(kernel_trap, 16); FRAME_OFFSET(epc, 24); FRAME_OFFSET(kernel_hartid, 32);
FRAME_OFFSET(ra, 40); FRAME_OFFSET(sp, 48); FRAME_OFFSET(gp, 56);
FRAME_OFFSET(tp, 64); FRAME_OFFSET(t0, 72); FRAME_OFFSET(t1, 80);
FRAME_OFFSET(t2, 88); FRAME_OFFSET(s0, 96); FRAME_OFFSET(s1, 104);
FRAME_OFFSET(a0, 112); FRAME_OFFSET(a1, 120); FRAME_OFFSET(a2, 128);
FRAME_OFFSET(a3, 136); FRAME_OFFSET(a4, 144); FRAME_OFFSET(a5, 152);
FRAME_OFFSET(a6, 160); FRAME_OFFSET(a7, 168); FRAME_OFFSET(s2, 176);
FRAME_OFFSET(s3, 184); FRAME_OFFSET(s4, 192); FRAME_OFFSET(s5, 200);
FRAME_OFFSET(s6, 208); FRAME_OFFSET(s7, 216); FRAME_OFFSET(s8, 224);
FRAME_OFFSET(s9, 232); FRAME_OFFSET(s10, 240); FRAME_OFFSET(s11, 248);
FRAME_OFFSET(t3, 256); FRAME_OFFSET(t4, 264); FRAME_OFFSET(t5, 272);
FRAME_OFFSET(t6, 280);
_Static_assert(sizeof(struct trapframe) == 288, "trapframe size");
_Static_assert(LAB2_TICK > 0, "positive timeslice");

extern void machine_timervec(void);
extern void kernelvec(void);
extern char trampoline[];
extern char uservec[];
extern char userret[];

struct spinlock tickslock;
uint ticks;

static uint64 timer_scratch[NCPU][5];

void
timerinit(void)
{
  int id = (int)r_mhartid();
  volatile uint64 *mtime = (volatile uint64 *)CLINT_MTIME;
  volatile uint64 *mtimecmp = (volatile uint64 *)CLINT_MTIMECMP(id);
  *mtimecmp = *mtime + TIMER_INTERVAL;

  uint64 *scratch = timer_scratch[id];
  scratch[3] = CLINT_MTIMECMP(id);
  scratch[4] = TIMER_INTERVAL;

  asm volatile("csrw mscratch, %0" : : "r"(scratch) : "memory");
  asm volatile("csrw mtvec, %0" : : "r"(machine_timervec));
  w_mie(M_TIMER_IRQ);
}

void
trapinit(void)
{
  initlock(&tickslock, "time");
}

void
trapinithart(void)
{
  w_stvec((uint64)kernelvec);
  w_sie(SIE_SEIE | S_SOFTWARE_IRQ);
}

void
plicinit(void)
{
  *(volatile uint *)(PLIC_PRIORITY + 4 * UART0_IRQ) = 1;
}

void
plicinithart(void)
{
  int hart = cpuid();
  *(volatile uint *)PLIC_SENABLE(hart) = 1U << UART0_IRQ;
  *(volatile uint *)PLIC_SPRIORITY(hart) = 0;
  if (hart == 0)
    uartenable_rx();
}

static int
handle_interrupt(uint64 cause)
{
  if (cause == IRQ_SUPERVISOR_EXTERNAL) {
    int hart = cpuid();
    volatile uint *claim = (volatile uint *)PLIC_SCLAIM(hart);
    uint irq;
    while ((irq = *claim) != 0) {
      if (irq == UART0_IRQ)
        uartintr();
      *claim = irq;
    }
    return 1;
  }
  if (cause == IRQ_SUPERVISOR_SOFTWARE) {
    asm volatile("csrc sip, %0" : : "rK"(S_SOFTWARE_IRQ) : "memory");
    if (cpuid() == 0) {
      acquire(&tickslock);
      ticks++;
      wakeup(&ticks);
      release(&tickslock);
      proc_on_tick();
    }
    return 2;
  }
  return 0;
}

void
kerneltrap(void)
{
  uint64 sepc = r_sepc();
  uint64 sstatus = r_sstatus();
  uint64 cause = r_scause();

  if ((sstatus & SSTATUS_SPP) == 0)
    panic("kerneltrap: not from supervisor mode");
  if (intr_get())
    panic("kerneltrap: interrupts enabled");

  int which = handle_interrupt(cause);
  if (which == 0) {
    printf("kernel trap: scause=0x%lx sepc=0x%lx stval=0x%lx\n",
           cause, sepc, r_stval());
    panic("kerneltrap");
  }

  w_sepc(sepc);
  w_sstatus(sstatus);
}

void
usertrapret(void)
{
  struct proc *p = myproc();

  intr_off();

  uint64 trampoline_uservec = TRAMPOLINE + ((uint64)uservec - (uint64)trampoline);
  w_stvec(trampoline_uservec);

  p->trapframe->kernel_satp = r_satp();
  p->trapframe->kernel_sp = p->kstack + PGSIZE;
  p->trapframe->kernel_trap = (uint64)usertrap;
  p->trapframe->kernel_hartid = r_tp();

  uint64 status = r_sstatus();
  status &= ~SSTATUS_SPP;
  status |= SSTATUS_SPIE;
  w_sstatus(status);
  w_sepc(p->trapframe->epc);

  uint64 satp = MAKE_SATP(p->pagetable);
  uint64 trampoline_userret = TRAMPOLINE + ((uint64)userret - (uint64)trampoline);
  ((void (*)(uint64))trampoline_userret)(satp);
  __builtin_unreachable();
}

uint64
usertrap(void)
{
  w_stvec((uint64)kernelvec);

  if ((r_sstatus() & SSTATUS_SPP) != 0)
    panic("usertrap: not from user mode");

  struct proc *p = myproc();
  p->trapframe->epc = r_sepc();
  uint64 cause = r_scause();

  if (cause == USER_ECALL) {
    if (proc_killed(p))
      proc_exit(-1);
    p->trapframe->epc += 4;
    intr_on();
    syscall(p->trapframe);
  } else {
    int which = handle_interrupt(cause);
    if (which == 0) {
      printf("usertrap: pid=%d killed, scause=0x%lx sepc=0x%lx stval=0x%lx\n",
             p->pid, cause, p->trapframe->epc, r_stval());
      proc_exit(-1);
    }
    if (which == 2) {
      acquire(&p->lock);
      p->cpu_ticks++;
      p->last_slice_ticks++;
      int preempt = (p->last_slice_ticks >= LAB2_TICK);
      if (preempt) {
        p->eff_prio = p->base_prio;
        p->wait_ticks = 0;
      }
      release(&p->lock);
      if (preempt)
        yield();
    }
  }

  if (proc_killed(p))
    proc_exit(-1);

  usertrapret();
}
