/* Arranque mínimo del programa de prueba: carga en 0x2003_4000 (RAM de
   usuario ZX-V), pila en lo alto de la RAM de usuario. */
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
    .insn i 0x0b, 0, a0, a0, 0      /* servicio 0: salir con código a0 */
3:  j    3b
