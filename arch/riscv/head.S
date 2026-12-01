/*
 * Slyvixen - RISC-V reset entry (machine mode, one hart)
 *
 * Interrupts off, the trap vector, gp and sp, .data copied and .bss zeroed,
 * then main(). The linker script (the board's) provides the symbols.
 */
    .section .text.start, "ax"
    .global _start
_start:
    csrw    mie, zero
    csrci   mstatus, 8                  /* MIE off */
    la      t0, sly_rv_trap_entry
    csrw    mtvec, t0
    .option push
    .option norelax
    la      gp, __global_pointer$
    .option pop
    la      sp, _estack
    /* other harts (a multi-hart chip) wait here for good */
    csrr    t0, mhartid
    bnez    t0, 9f
    la      t0, _sidata
    la      t1, _sdata
    la      t2, _edata
1:  bgeu    t1, t2, 2f
    lw      t3, 0(t0)
    sw      t3, 0(t1)
    addi    t0, t0, 4
    addi    t1, t1, 4
    j       1b
2:  la      t1, _sbss
    la      t2, _ebss
3:  bgeu    t1, t2, 4f
    sw      zero, 0(t1)
    addi    t1, t1, 4
    j       3b
4:  call    main
9:  wfi
    j       9b

/* Any trap while the bootloader runs (it uses no interrupts) is a fault:
 * C decides what to note, then resets. Aligned for mtvec's direct mode. */
    .align 2
    .global sly_rv_trap_entry
sly_rv_trap_entry:
    la      sp, _estack
    call    sly_rv_fault
    j       sly_rv_trap_entry
