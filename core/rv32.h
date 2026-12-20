/*
 * rv32.h -- intérprete RISC-V RV32 para una implementación no oficial de la
 * máquina ZX-V (especificación CC BY 4.0 de cronomantic).
 *
 * Perfil (spec §2.1): RV32IMAC + Zicsr + Zifencei + Zba + Zbb + Zbs + Zbkb +
 * Zcb + Zcmp, modo M, little-endian, accesos desalineados = excepción.
 *
 * Diseño: código predecodificado e "hilado" (computed goto). Cada media
 * palabra de las zonas ejecutables tiene una entrada; los saltos relativos
 * se resuelven al decodificar como desplazamientos entre entradas.
 */
#ifndef RV32_H
#define RV32_H

#include <stdint.h>
#include <stddef.h>

/* Mapa de memoria ZX-V (spec §3.1) */
#define RV_FLASH_BASE  0x10000000u
#define RV_FLASH_SIZE  0x0067B000u   /* firmware + ROM + disco ROM          */
#define RV_XFLASH_SIZE 0x000C0000u   /* parte ejecutable: firmware + ROM    */
#define RV_RAM_BASE    0x20000000u
#define RV_RAM_SIZE    0x00082000u   /* hasta 0x2008_1FFF                   */

typedef struct rv_insn {
    const void *op;      /* dirección de la etiqueta del manejador        */
    int32_t  imm;        /* inmediato, o desplazamiento en entradas         */
    uint32_t aux;        /* valor de enlace (pc+len), destino absoluto...   */
    uint8_t  rd, rs1, rs2;
    uint8_t  step;       /* 1 = instrucción de 16 bits, 2 = de 32 bits      */
    uint8_t  xc;         /* ciclos de más (Hazard3), sin los de los saltos  */
} rv_insn;

enum rv_stop {
    RV_BUDGET = 0,       /* se acabó el presupuesto de instrucciones        */
    RV_STOPPED,          /* un servicio pidió parar                         */
    RV_FAULT,            /* excepción sin manejador (ver cause/tval)        */
    RV_WFI,              /* WFI sin interrupción pendiente                  */
};

typedef struct rv_cpu rv_cpu;
/* Servicio "custom-0" (opcode 0x0B): n = inmediato de 12 bits.
   Devuelve 0 para seguir, distinto de 0 para parar. */
typedef int (*rv_custom_fn)(rv_cpu *c, int n);

struct rv_cpu {
    uint32_t x[33];          /* x[32] = sumidero de las escrituras a x0     */
    uint64_t jitf[29];       /* estado del JIT (ver jit_a64.c)              */
    uint8_t *ram;            /* RV_RAM_SIZE bytes                           */
    uint8_t *flash;          /* RV_FLASH_SIZE bytes (solo lectura)          */
    rv_insn *dram;           /* entradas de la RAM (RV_RAM_SIZE/2 + 2)      */
    rv_insn *dflash;         /* entradas de la flash ejecutable             */
    uint8_t  codepage_ram[RV_RAM_SIZE >> 12];
    rv_insn *ip;             /* próxima instrucción                         */
    uint64_t instret;        /* ciclos (como el Hazard3; ver rv_cycles)     */
    uint32_t btb;            /* pc del salto del BTB (0 = vacío; ver RV_BTB) */
    uint32_t sfrac;          /* décimas de ciclo de las escrituras pequeñas  */
    /* Servicio de tiempo que el JIT calcula sin llamar a c->custom:
       custom-0 con inmediato tus_svc (0 = ninguno) deja en a0
       tus_t + min((instret - tus_base) / tus_div, tus_max) y cuesta
       tus_extra ciclos más (lo mismo que haría el servicio). */
    uint32_t tus_svc, tus_div, tus_max, tus_t, tus_extra;
    uint64_t tus_base;
    uint32_t csr[4096];
    uint32_t cause, tval;    /* de la última excepción                      */
    uint32_t res_addr;       /* reserva de LR/SC                            */
    int      res_valid;
    rv_custom_fn custom;
    void    *user;
    const void *lbl_decode;  /* rellenado por rv_init                       */
};

int      rv_init(rv_cpu *c);                 /* reserva y prepara tablas    */
void     rv_free(rv_cpu *c);
int      rv_set_pc(rv_cpu *c, uint32_t pc);  /* 0 si la dirección es válida */
uint32_t rv_get_pc(const rv_cpu *c);
int      rv_run(rv_cpu *c, int32_t budget);  /* devuelve enum rv_stop       */
void     rv_flush_code(rv_cpu *c);           /* invalida todo lo decodificado */
int      rv_take_trap(rv_cpu *c, uint32_t cause, uint32_t tval, uint32_t epc);
void     rv_poll_irq(rv_cpu *c);             /* toma una interrupción pendiente */
void     rv_invalidate(rv_cpu *c, uint32_t pc); /* fuerza a redecodificar pc */
/* La RAM [addr, addr+len) se ha escrito desde fuera de la CPU (un fichero). */
void     rv_invalidate_range(rv_cpu *c, uint32_t addr, uint32_t len);

/* Depuración: se llama en cada lectura (write = 0) y escritura de una CSR. */
extern void (*rv_csr_hook)(const rv_cpu *c, int write, uint32_t n, uint32_t v);

/* Ciclos de una instrucción en el Hazard3 de la Pico 2 (su documentación,
   "Instruction Cycle Counts", corregida con la máquina real), sin los de los
   saltos condicionales, que dependen del BTB (ver RV_BTB).  op e in son los
   de rv_decode_pc. */
int rv_cycles(rv_cpu *c, uint32_t pc, int op, const rv_insn *in);

/* Ciclos de más de un salto tomado a la flash (la espera del XIP), calibrado
   con el emulador oficial; y +1 si el destino es una instrucción de 32 bits
   sin alinear. */
#ifndef RV_FLASH_JUMP
#define RV_FLASH_JUMP 2
#endif

/* RV_BTB: los saltos condicionales del Hazard3 de la RP2350, medidos en la
   máquina real con ZXV-BENCH (20-12-2026): un BTB de una entrada guarda el
   último salto hacia atrás tomado.  Si se vuelve a tomar, 1 ciclo (y sin el
   +1 del destino sin alinear); tomado sin estar en el BTB, 2; en el BTB y no
   tomado, 2, y el BTB se vacía.  Hacia delante: no tomado 1, tomado 2. */

/* Escrituras de byte y de media palabra: de media 0,3 ciclos más (medido en
   la máquina real: 0,299 y 0,307 en dos pruebas distintas). */
#ifndef RV_SUBSTORE
#define RV_SUBSTORE 3
#endif

#endif
