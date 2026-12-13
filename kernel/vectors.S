#include "defs.h"

        .section .text
        .balign 4
        .globl machine_timervec
machine_timervec:
        # mscratch points to timer_scratch[hart][0..4]:
        #   0: saved t1, 8: saved t2, 16: saved t3
        #  24: CLINT_MTIMECMP(hart), 32: TIMER_INTERVAL
        csrrw t0, mscratch, t0
        sd t1, 0(t0)
        sd t2, 8(t0)
        sd t3, 16(t0)

        csrr t1, mcause
        li t2, 0x8000000000000007
        bne t1, t2, machine_trap

        li t1, CLINT_MTIME
        ld t2, 0(t1)
        ld t3, 32(t0)
        add t2, t2, t3
        ld t1, 24(t0)
        sd t2, 0(t1)
        csrsi mip, 2             # Notify the delegated S-mode handler (SSIP).

        ld t1, 0(t0)
        ld t2, 8(t0)
        ld t3, 16(t0)
        csrrw t0, mscratch, t0
        mret

        .balign 4
        .globl kernelvec
kernelvec:
        # S-mode traps arrive on the active kernel stack with SIE off.
        # Do not overwrite tp on return so hardware hartid stays intact.
        addi sp, sp, -256
        sd ra,   0(sp)
        sd gp,  16(sp)
        sd t0,  32(sp)
        sd t1,  40(sp)
        sd t2,  48(sp)
        sd s0,  56(sp)
        sd s1,  64(sp)
        sd a0,  72(sp)
        sd a1,  80(sp)
        sd a2,  88(sp)
        sd a3,  96(sp)
        sd a4, 104(sp)
        sd a5, 112(sp)
        sd a6, 120(sp)
        sd a7, 128(sp)
        sd s2, 136(sp)
        sd s3, 144(sp)
        sd s4, 152(sp)
        sd s5, 160(sp)
        sd s6, 168(sp)
        sd s7, 176(sp)
        sd s8, 184(sp)
        sd s9, 192(sp)
        sd s10,200(sp)
        sd s11,208(sp)
        sd t3, 216(sp)
        sd t4, 224(sp)
        sd t5, 232(sp)
        sd t6, 240(sp)

        call kerneltrap

        ld ra,   0(sp)
        ld gp,  16(sp)
        ld t0,  32(sp)
        ld t1,  40(sp)
        ld t2,  48(sp)
        ld s0,  56(sp)
        ld s1,  64(sp)
        ld a0,  72(sp)
        ld a1,  80(sp)
        ld a2,  88(sp)
        ld a3,  96(sp)
        ld a4, 104(sp)
        ld a5, 112(sp)
        ld a6, 120(sp)
        ld a7, 128(sp)
        ld s2, 136(sp)
        ld s3, 144(sp)
        ld s4, 152(sp)
        ld s5, 160(sp)
        ld s6, 168(sp)
        ld s7, 176(sp)
        ld s8, 184(sp)
        ld s9, 192(sp)
        ld s10,200(sp)
        ld s11,208(sp)
        ld t3, 216(sp)
        ld t4, 224(sp)
        ld t5, 232(sp)
        ld t6, 240(sp)
        addi sp, sp, 256
        sret
