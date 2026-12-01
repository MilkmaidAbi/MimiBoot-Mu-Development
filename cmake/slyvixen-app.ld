/*
 * A Cortex-M app's sections, for slyvixen_app(): the slot's MEMORY (FLASH, RAM)
 * comes from the bootloader's app-slot-<slot>.ld. The vector table goes first
 * (an image's entry is its vector table, 0x1000 into the slot). Exports
 * _estack, _sidata/_sdata/_edata, _sbss/_ebss for the app's startup code.
 */
ENTRY(Reset_Handler)

SECTIONS
{
    .isr_vector : { KEEP(*(.isr_vector)) } > FLASH

    .text : {
        *(.text .text.*)
        *(.rodata .rodata.*)
        KEEP(*(.init)) KEEP(*(.fini))
        . = ALIGN(4);
    } > FLASH

    .ARM.exidx : { *(.ARM.exidx* .gnu.linkonce.armexidx.*) } > FLASH

    /* the bootloader's handoff (SLY_HANDOFF_BUFFER) and anything else that must survive startup */
    .noinit (NOLOAD) : {
        . = ALIGN(8);
        *(.uninitialized_data .uninitialized_data.*)
        *(.noinit .noinit.*)
    } > RAM

    .data : {
        . = ALIGN(4);
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH
    _sidata = LOADADDR(.data);

    .bss (NOLOAD) : {
        . = ALIGN(4);
        _sbss = .;
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM

    _estack = ORIGIN(RAM) + LENGTH(RAM);

    /DISCARD/ : { *(.ARM.attributes) *(.comment) }
}
