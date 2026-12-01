/* Slyvixen on QEMU riscv32 virt: code in flash bank 0, RAM at the top of DRAM */
MEMORY {
  FLASH (rx)  : ORIGIN = 0x20000000, LENGTH = 256K
  RAM   (rwx) : ORIGIN = 0x87F00000, LENGTH = 1M
}
ENTRY(_start)
SECTIONS {
  .text : {
    KEEP(*(.text.start))
    *(.text .text.*)
    *(.rodata .rodata.* .srodata .srodata.*)
    . = ALIGN(4);
  } > FLASH
  /* first in RAM: not zeroed at start, so a note survives a reset */
  .noinit (NOLOAD) : { *(.noinit .noinit.*) . = ALIGN(4); } > RAM
  _sidata = LOADADDR(.data);
  .data : {
    _sdata = .;
    *(.data .data.*)
    . = ALIGN(8);
    __global_pointer$ = . + 0x800;
    *(.sdata .sdata.*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH
  .bss (NOLOAD) : {
    _sbss = .;
    *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM
  _estack = ORIGIN(RAM) + LENGTH(RAM);
  ASSERT(_ebss + 0x4000 <= _estack, "Slyvixen: no room for a 16 KB stack")
  /DISCARD/ : { *(.note .note.* .comment .riscv.attributes) }
}
