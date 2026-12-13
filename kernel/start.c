#include "types.h"
#include "riscv.h"
#include "defs.h"

void
start(void)
{
  // Bare addresses are physical addresses; start initializes M-mode per hart.
  w_satp(0);
  asm volatile("sfence.vma zero, zero" ::: "memory");

  // TOR, not NAPOT: A=01, R/W/X=1, L=0. Matches the course's values.
  w_pmpaddr0(0x3fffffffffffffull);
  w_pmpcfg0(0xf);

  w_stvec((uint64)supervisor_trap);
  w_medeleg(0xffff);
  w_mideleg(0xffff);
  w_mie(0);
  w_sie(0);

  uint64 status = r_mstatus();
  // Clear MIE, MPIE, SIE, SPIE and MPRV, then select S mode for mret.
  status &= ~(MSTATUS_MPP_MASK | (1UL << 3) | (1UL << 7) |
              (1UL << 1) | (1UL << 5) | (1UL << 17));
  status |= MSTATUS_MPP_S;
  w_mstatus(status);
  w_mepc((uint64)main);
  w_tp(r_mhartid());
#ifndef LAB1_ONLY
  // Allow S-mode and U-mode (via syscall) to read cycle/time/instret CSRs.
  w_mcounteren(r_mcounteren() | 0x7);
  timerinit();
#endif
  asm volatile("mret" ::: "memory");
  __builtin_unreachable();
}
