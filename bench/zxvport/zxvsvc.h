/* Servicios del banco de pruebas (instrucción custom-0, opcode 0x0B).
   Solo para el benchmark: no forman parte de la interfaz ZX-V. */
#ifndef ZXVSVC_H
#define ZXVSVC_H

#define ZXV_SVC(n, a)                                                    \
    ({ register unsigned _a0 __asm__("a0") = (unsigned)(a);              \
       __asm__ volatile(".insn i 0x0b, 0, a0, a0, " #n                   \
                        : "+r"(_a0) : : "memory");                       \
       _a0; })

#define zxv_exit(code)  ((void)ZXV_SVC(0, code))
#define zxv_putchar(ch) ((void)ZXV_SVC(1, (unsigned char)(ch)))
#define zxv_time_us()   ZXV_SVC(2, 0)
#define zxv_mark(on)    ((void)ZXV_SVC(3, on))

#endif
