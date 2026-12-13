#include "course_sid.h"
#include "param.h"

        .section .text
        .globl _entry
        .option norelax
_entry:
        csrci mstatus, 8         # MIE=0 before installing a trap vector or stack.
        csrw mie, zero          # Disable individual interrupt sources too.
        la t0, machine_trap     # PC-relative address; no initialized gp needed.
        csrw mtvec, t0          # Direct mode, aligned base (low two bits zero).
        csrr t0, mhartid

#ifdef LAB1_ONLY
        bnez t0, park           # Lab 1 only boots hart 0.
#else
        li t1, NCPU
        bgeu t0, t1, park       # Park harts >= NCPU.
        bnez t0, .Lwait_bss     # Secondary harts wait until hart 0 clears BSS.
#endif

        la t0, __bss_start      # Exported by ld, without changing kernel.ld.
        la t1, __bss_end        # Exclusive end; byte stores handle any tail.
.Lclear:
        bgeu t0, t1, .Lstack    # Check bounds before the store.
        sb zero, 0(t0)          # Initialize C static storage and the stack.
        addi t0, t0, 1          # Advance one byte.
        j .Lclear              # Continue until BSS is empty.
.Lstack:
#ifdef LAB1_ONLY
        la sp, boot_stack_top  # Stack grows down from this 16-byte boundary.
#else
        fence rw, rw
        la t2, bss_ready
        li t3, 1
        sw t3, 0(t2)
        fence rw, rw
        li t0, 0                # hart 0
.Lset_sp:
        la sp, boot_stack
        li t1, LAB1_STACK_KB * 1024
        addi t0, t0, 1
        mul t1, t1, t0
        add sp, sp, t1          # sp = boot_stack + (mhartid + 1) * stack_size
#endif
        call start             # Enter C in M mode; start mret's to main.
        j park                 # Defensive fallback if start ever returns.

#ifndef LAB1_ONLY
.Lwait_bss:
        la t2, bss_ready
        lw t3, 0(t2)
        beqz t3, .Lwait_bss
        fence rw, rw
        j .Lset_sp
#endif

park:
        wfi                    # No stack or shared memory accesses by parked harts.
        j park                 # WFI may return even with interrupts disabled.

        .balign 4
        .globl machine_trap
machine_trap:
        wfi                    # Preserve mcause/mepc/mtval for inspection.
        j machine_trap         # No UART output that could mask the failure.

        .balign 4
        .globl supervisor_trap
supervisor_trap:
        wfi                    # Preserve scause/sepc/stval for inspection.
        j supervisor_trap

#ifndef LAB1_ONLY
        .section .data
        .balign 4
bss_ready:
        .word 0
#endif

        .section .bss
        .balign 16
        .globl boot_stack
boot_stack:
#ifdef LAB1_ONLY
        .space LAB1_STACK_KB * 1024
#else
        .space LAB1_STACK_KB * 1024 * NCPU
#endif
        .globl boot_stack_top
boot_stack_top:
