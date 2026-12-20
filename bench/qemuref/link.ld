OUTPUT_ARCH(riscv)
ENTRY(_start)
MEMORY { URAM (rwx) : ORIGIN = 0x80000000, LENGTH = 1M }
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
    __stack_top = 0x80100000;
    /DISCARD/ : { *(.comment) *(.riscv.attributes) *(.eh_frame*) }
}
