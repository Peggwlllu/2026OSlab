#include "course_sid.h"

        .section .text
        .globl _entry
        .option norelax
_entry:
        csrci mstatus, 8         # MIE=0 before installing a trap vector or stack.
        csrw mie, zero          # Disable individual interrupt sources too.
        la t0, machine_trap     # PC-relative address; no initialized gp needed.
        csrw mtvec, t0          # Direct mode, aligned base (low two bits zero).
        csrr t0, mhartid        # Only hart 0 owns the boot stack and console.
        bnez t0, park           # Other harts must not clear shared BSS.

        la t0, __bss_start      # Exported by ld, without changing kernel.ld.
        la t1, __bss_end        # Exclusive end; byte stores handle any tail.
.Lclear:
        bgeu t0, t1, .Lstack    # Check bounds before the store.
        sb zero, 0(t0)          # Initialize C static storage and the stack.
        addi t0, t0, 1          # Advance one byte.
        j .Lclear              # Continue until BSS is empty.
.Lstack:
        la sp, boot_stack_top  # Stack grows down from this 16-byte boundary.
        call start             # Enter C in M mode; start mret's to main.
        j park                 # Defensive fallback if start ever returns.

park:
        wfi                    # No stack or shared memory accesses by APs.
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

        .section .bss
        .balign 16
        .globl boot_stack
boot_stack:
        .space LAB1_STACK_KB * 1024
        .globl boot_stack_top
boot_stack_top:
