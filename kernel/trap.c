#include <stddef.h>
#include "lab2.h"
#include "course_sid.h"
#include "defs.h"
#include "memlayout.h"
#include "riscv.h"

#define IRQ_FLAG (1UL << 63)
#define IRQ_SUPERVISOR_SOFTWARE (IRQ_FLAG | 1)
#define IRQ_SUPERVISOR_EXTERNAL (IRQ_FLAG | 9)
#define S_SOFTWARE_IRQ (1UL << 1)
#define M_TIMER_IRQ (1UL << 7)
#define USER_ECALL 8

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
extern void uservec(void);
extern char boot_stack_top[];
uint64 usertrap(void);

static uint64 timer_scratch[2];
static volatile uint64 lab2_ticks;
static volatile uint64 lab2_timeslices;

void
timerinit(void)
{
  volatile uint64 *mtime = (volatile uint64 *)LAB2_MTIME;
  volatile uint64 *mtimecmp = (volatile uint64 *)LAB2_MTIMECMP;
  *mtimecmp = *mtime + LAB2_TICK_CYCLES;
  asm volatile("csrw mscratch, %0" : : "r"(timer_scratch) : "memory");
  asm volatile("csrw mtvec, %0" : : "r"(machine_timervec));
  w_mie(M_TIMER_IRQ);
}

void
trapinit(void)
{
  w_stvec((uint64)kernelvec);
  *(volatile uint *)(PLIC_PRIORITY + 4 * UART0_IRQ) = 1;
  *(volatile uint *)PLIC_SPRIORITY(0) = 0;
  *(volatile uint *)PLIC_SENABLE(0) = 1U << UART0_IRQ;
  uartenable_rx();
  w_sie(SIE_SEIE | S_SOFTWARE_IRQ);
}

static void
fault(const char *mode, uint64 cause)
{
  printf("%s trap: scause=0x%lx sepc=0x%lx stval=0x%lx\n",
         mode, cause, r_sepc(), r_stval());
  uartflush();
  for (;;)
    asm volatile("wfi");
}

static int
handle_interrupt(uint64 cause)
{
  if (cause == IRQ_SUPERVISOR_EXTERNAL) {
    volatile uint *claim = (volatile uint *)PLIC_SCLAIM(0);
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
    if (++lab2_ticks % LAB2_TICK == 0)
      lab2_timeslices++;
    return 1;
  }
  return 0;
}

void
kerneltrap(void)
{
  uint64 cause = r_scause();
  if (!handle_interrupt(cause))
    fault("kernel", cause);
}

void
usertrapret(void)
{
  intr_off();
  LIVE_FRAME->kernel_satp = 0;
  LIVE_FRAME->kernel_sp = (uint64)boot_stack_top;
  LIVE_FRAME->kernel_hartid = 0;

  LIVE_FRAME->kernel_trap = (uint64)usertrap;

  uint64 status = r_sstatus() & ~SSTATUS_SPP;
  w_sstatus(status | SSTATUS_SPIE);
  w_sepc(LIVE_FRAME->epc);
  w_stvec((uint64)uservec);
}

uint64
usertrap(void)
{
  w_stvec((uint64)kernelvec);
  LIVE_FRAME->epc = r_sepc();
  uint64 cause = r_scause();

  if (cause == USER_ECALL) {
    LIVE_FRAME->epc += 4;
    syscall(LIVE_FRAME);
  } else if (!handle_interrupt(cause)) {
    fault("user", cause);
  }

  proc_resume();
  usertrapret();
  return 0;  // trampoline.S falls through to userret with the Bare satp in a0.
}
