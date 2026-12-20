/* jit_a64.h -- traductor dinámico RV32 (perfil ZX-V) -> AArch64. */
#ifndef JIT_A64_H
#define JIT_A64_H
#include "rv32.h"

typedef struct jit_stats {
    uint32_t blocks;      /* bloques traducidos                       */
    uint32_t flushes;     /* vaciados completos de la caché de código */
    uint32_t links;       /* saltos directos encadenados              */
    uint64_t interp;      /* instrucciones ejecutadas por el intérprete */
    uint32_t code_bytes;  /* código generado en la caché actual       */
    uint64_t exits;       /* entradas al código traducido (salidas al despachador) */
    uint64_t slowmem;     /* accesos a memoria por el camino lento    */
    uint64_t customs;     /* servicios (custom-0) llamados desde el código traducido */
    uint64_t fasttime;    /* time_us traducidos en línea (no cuentan en customs) */
} jit_stats;

int  jit_init(rv_cpu *c);                 /* después de rv_init          */
void jit_flush(rv_cpu *c);                /* tras escribir código desde fuera */
void jit_invalidate_range(rv_cpu *c, uint32_t addr, uint32_t len);   /* RAM escrita desde fuera */
int  jit_run(rv_cpu *c, int32_t budget);  /* como rv_run (enum rv_stop)  */
const jit_stats *jit_get_stats(void);
/* depuración: 'T' bloque traducido (info = nº instr), 'I' interpretada,
   'X' salida al despachador (info = sitio a encadenar) */
extern void (*jit_trace)(int ev, uint32_t pc, uint32_t info);

#endif
