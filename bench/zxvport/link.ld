OUTPUT_ARCH(riscv)
ENTRY(_start)
MEMORY { URAM (rwx) : ORIGIN = 0x20034000, LENGTH = 240K }
SECTIONS
{
    .text : { KEEP(*(.text.start)) *(.text .text.*) } > URAM
    .rodata : { *(.rodata .rodata.* .srodata .srodata.*) } > URAM
    .data : ALIGN(4) {
        __global_pointer$ = . + 0x800;
        *(.data .data.* .sdata .sdata.*)
    } > URAM
    .bss (NOLOAD) : ALIGN(4) {
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > URAM
    __stack_top = 0x20070000;
    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) }
}
