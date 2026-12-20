    .section .text.start, "ax"
    .globl _start
_start:
    .option push
    .option norelax
    la   gp, __global_pointer$
    .option pop
    la   sp, __stack_top
    la   a0, __bss_start
    la   a1, __bss_end
1:  bgeu a0, a1, 2f
    sw   zero, 0(a0)
    addi a0, a0, 4
    j    1b
2:  call main
    li   t0, 0x100000          /* sifive_test: 0x5555 = salir */
    li   t1, 0x5555
    sw   t1, 0(t0)
3:  j    3b
