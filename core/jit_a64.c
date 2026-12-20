/*
 * jit_a64.c -- traductor dinámico RV32 (perfil ZX-V) -> AArch64.
 *
 * Bloques básicos de RISC-V se traducen a código AArch64 la primera vez que
 * se ejecutan.  24 de los 31 registros RISC-V viven fijos en registros del
 * ARM; los otros 7 (tp, s10, s11, t3-t6, poco usados) en rv_cpu.x[].
 * Las instrucciones raras (CSR, ecall, AMO, custom...) las ejecuta el
 * intérprete, de una en una, fuera del código traducido.
 *
 * Registros del ARM:
 *   x0-x15, x18, x23-x29  registros RISC-V (ver HR[])
 *   x16, x17              temporales (T0, T1)
 *   x19                   rv_cpu *
 *   x20                   RAM del invitado (desplazamiento = dirección ^ 0x2000_0000)
 *   x21                   presupuesto de instrucciones
 *   x22                   mapa de código (1 byte por cada 16 bytes de RAM)
 *   x30                   temporal / enlace
 *
 * Acceso rápido a RAM:  off = addr ^ 0x2000_0000; si (off & 0xFFF80000|(tam-1))
 * es cero, la dirección está en 0x2000_0000-0x2007_FFFF y alineada.  Todo lo
 * demás (flash, zona reservada, desalineados, código modificado) va por el
 * camino lento en C.
 */
#if defined(__aarch64__)

#include "jit_a64.h"
#include "rv32_ops.h"
#include <string.h>

void *rv_host_alloc(size_t n);
void  rv_host_free(void *p);

#define CODE_SIZE   (16u << 20)
#define CODE_MARGIN (64u << 10)
#define MAX_BLOCK   96
#define NRAMH       (RV_RAM_SIZE / 2u)
#define NFLASHH     (RV_XFLASH_SIZE / 2u)
#define CODEMAP_SH  4                       /* 1 byte por cada 16 bytes de RAM */
#define CODEMAP_N   (RV_RAM_SIZE >> CODEMAP_SH)

/* Índices de rv_cpu.jitf[] */
enum {
    J_PC, J_LINK, J_RAMTAB, J_CODEBASE, J_BUDGET, J_RAMPTR, J_CODEMAP,
    J_HELPER, J_KIND, J_STOP, J_SAVE, /* 18 huecos: x0-x15, x18, x30 */
    J_TUSK = J_SAVE + 18      /* instret + presupuesto de entrada - tus_base */
};
#define JOFF(i) ((uint32_t)(offsetof(rv_cpu, jitf) + 8u * (i)))
#define XOFF(g) ((uint32_t)(offsetof(rv_cpu, x) + 4u * (g)))
#define BTBOFF  ((uint32_t)offsetof(rv_cpu, btb))
#define SFRACOFF ((uint32_t)offsetof(rv_cpu, sfrac))
#define TUSOFF(f) ((uint32_t)offsetof(rv_cpu, f))
#define SF64 0x80000000u

#define T0 16
#define T1 17
#define RCPU 19
#define RRAM 20
#define RBUD 21
#define RMAP 22
#define RLR 30
#define ZR 31

/* registro del ARM de cada registro RISC-V (-1: en memoria) */
static const int8_t HR[32] = {
    -1,  0,  1, 29, -1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12,
    13, 14, 15, 18, 23, 24, 25, 26, 27, 28, -1, -1, -1, -1, -1, -1,
};

enum { C_EQ, C_NE, C_HS, C_LO, C_MI, C_PL, C_VS, C_VC, C_HI, C_LS, C_GE, C_LT, C_GT, C_LE };

/* ------------------------------------------------------------------ */
/* Estado                                                              */

static uint32_t *code_base, *code_end, *code_ptr, *code_dyn;  /* code_dyn: tras rutinas fijas */
static uint32_t *ramtab, *flashtab;   /* desplazamiento (en bytes) desde code_base, 0 = nada */
static uint8_t  *codemap;
static uint8_t  *codebits;            /* 1 bit por media palabra de RAM traducida */
static uint32_t *rt_exit, *rt_mem, *rt_ind, *rt_custom;
static void (*jit_enter)(rv_cpu *c, void *target);
static jit_stats stats;
void (*jit_trace)(int ev, uint32_t pc, uint32_t info);

/* ------------------------------------------------------------------ */
/* Codificación AArch64                                                */

static inline void E(uint32_t i) { *code_ptr++ = i; }

static uint32_t addsub_imm(int sub, int s, int is64, int rd, int rn, uint32_t imm)
{
    return (is64 ? 0x80000000u : 0) | (sub ? 0x40000000u : 0) | (s ? 0x20000000u : 0) |
           0x11000000u | ((imm & 0xfff) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
/* data-processing (registro desplazado): 31 = WZR */
static uint32_t dp_reg(uint32_t base, int rd, int rn, int rm, int shtype, int amount)
{
    return base | ((uint32_t)shtype << 22) | ((uint32_t)rm << 16) | ((uint32_t)amount << 10) |
           ((uint32_t)rn << 5) | (uint32_t)rd;
}
#define ADDr 0x0B000000u
#define SUBr 0x4B000000u
#define SUBSr 0x6B000000u
#define ANDr 0x0A000000u
#define BICr 0x0A200000u
#define ORRr 0x2A000000u
#define ORNr 0x2A200000u
#define EORr 0x4A000000u
#define EONr 0x4A200000u
#define ANDSr 0x6A000000u

static uint32_t dp2(uint32_t base, int rd, int rn, int rm)
{
    return base | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
#define LSLV 0x1AC02000u
#define LSRV 0x1AC02400u
#define ASRV 0x1AC02800u
#define RORV 0x1AC02C00u
#define SDIV 0x1AC00C00u
#define UDIV 0x1AC00800u

static uint32_t bfm(uint32_t base, int rd, int rn, int immr, int imms)
{
    return base | ((uint32_t)immr << 16) | ((uint32_t)imms << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
#define UBFMw 0x53000000u
#define SBFMw 0x13000000u
#define UBFMx 0xD3400000u
#define SBFMx 0x93400000u

static uint32_t csel(uint32_t base, int rd, int rn, int rm, int cond)
{
    return base | ((uint32_t)rm << 16) | ((uint32_t)cond << 12) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
#define CSELw  0x1A800000u
#define CSINCw 0x1A800400u
#define CSINVw 0x5A800000u

static uint32_t dp1(uint32_t base, int rd, int rn) { return base | ((uint32_t)rn << 5) | (uint32_t)rd; }
#define CLZw  0x5AC01000u
#define RBITw 0x5AC00000u
#define REVw  0x5AC00800u

/* LDR/STR (registro, UXTW): [Xn, Wm, uxtw] */
#define LDRw  0xB8604800u
#define STRw  0xB8204800u
#define LDRHw 0x78604800u
#define LDRSHw 0x78E04800u
#define STRHw 0x78204800u
#define LDRBw 0x38604800u
#define LDRSBw 0x38E04800u
#define STRBw 0x38204800u
static uint32_t ldst_reg(uint32_t base, int rt, int rn, int rm)
{
    return base | ((uint32_t)rm << 16) | ((uint32_t)rn << 5) | (uint32_t)rt;
}
static uint32_t ldr_w_imm(int rt, int rn, uint32_t off) { return 0xB9400000u | ((off / 4) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static uint32_t str_w_imm(int rt, int rn, uint32_t off) { return 0xB9000000u | ((off / 4) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static uint32_t ldr_x_imm(int rt, int rn, uint32_t off) { return 0xF9400000u | ((off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static uint32_t str_x_imm(int rt, int rn, uint32_t off) { return 0xF9000000u | ((off / 8) << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static uint32_t stp_x(int rt, int rt2, int rn, int32_t off) { return 0xA9000000u | (((uint32_t)(off / 8) & 0x7f) << 15) | ((uint32_t)rt2 << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }
static uint32_t ldp_x(int rt, int rt2, int rn, int32_t off) { return 0xA9400000u | (((uint32_t)(off / 8) & 0x7f) << 15) | ((uint32_t)rt2 << 10) | ((uint32_t)rn << 5) | (uint32_t)rt; }

static uint32_t b_to(const uint32_t *from, const uint32_t *to)  { return 0x14000000u | ((uint32_t)(to - from) & 0x3ffffff); }
static uint32_t bl_to(const uint32_t *from, const uint32_t *to) { return 0x94000000u | ((uint32_t)(to - from) & 0x3ffffff); }
static uint32_t bcond_to(const uint32_t *from, const uint32_t *to, int cond)
{
    return 0x54000000u | (((uint32_t)(to - from) & 0x7ffff) << 5) | (uint32_t)cond;
}
static uint32_t cbz_to(const uint32_t *from, const uint32_t *to, int nz, int rt)
{
    return (nz ? 0x35000000u : 0x34000000u) | (((uint32_t)(to - from) & 0x7ffff) << 5) | (uint32_t)rt;
}

/* Inmediato lógico de 32 bits; -1 si no es codificable */
static int32_t logimm32(uint32_t v)
{
    int size;
    if (v == 0 || v == 0xffffffffu) return -1;
    for (size = 2; size <= 32; size <<= 1) {
        uint32_t mask = size == 32 ? 0xffffffffu : (1u << size) - 1, e = v & mask, ones, r;
        int k, i, ok = 1;
        for (i = size; i < 32; i += size)
            if (((v >> i) & mask) != e) { ok = 0; break; }
        if (!ok) continue;
        k = __builtin_popcount(e);
        if (k == 0 || k == size) continue;
        ones = (k == 32) ? 0xffffffffu : (1u << k) - 1;
        for (r = 0; r < (uint32_t)size; r++) {
            uint32_t rot = r ? (((ones >> r) | (ones << (size - r))) & mask) : ones;
            if (rot == e) {
                uint32_t imms = ((~(uint32_t)(size * 2 - 1)) & 0x3f) | (uint32_t)(k - 1);
                return (int32_t)((r << 6) | imms);   /* immr:imms, N = 0 */
            }
        }
    }
    return -1;
}
static uint32_t logi(uint32_t base, int rd, int rn, int32_t enc)
{
    return base | ((uint32_t)(enc >> 6) << 16) | ((uint32_t)(enc & 0x3f) << 10) | ((uint32_t)rn << 5) | (uint32_t)rd;
}
#define ANDi  0x12000000u
#define ORRi  0x32000000u
#define EORi  0x52000000u
#define ANDSi 0x72000000u

static void mov32(int rd, uint32_t v)
{
    if ((v & 0xffff0000u) == 0) E(0x52800000u | (v << 5) | (uint32_t)rd);
    else if ((~v & 0xffff0000u) == 0) E(0x12800000u | ((~v & 0xffff) << 5) | (uint32_t)rd);
    else if ((v & 0xffff) == 0) E(0x52A00000u | ((v >> 16) << 5) | (uint32_t)rd);
    else {
        E(0x52800000u | ((v & 0xffff) << 5) | (uint32_t)rd);
        E(0x72A00000u | ((v >> 16) << 5) | (uint32_t)rd);
    }
}
static void movr(int rd, int rm) { if (rd != rm) E(dp_reg(ORRr, rd, ZR, rm, 0, 0)); }

/* rd = rn + imm  (rn != 31) */
static void addi32(int rd, int rn, int32_t imm)
{
    if (imm == 0) movr(rd, rn);
    else if (imm > 0 && imm < 4096) E(addsub_imm(0, 0, 0, rd, rn, (uint32_t)imm));
    else if (imm < 0 && imm > -4096) E(addsub_imm(1, 0, 0, rd, rn, (uint32_t)-imm));
    else { mov32(RLR, (uint32_t)imm); E(dp_reg(ADDr, rd, rn, RLR, 0, 0)); }
}

static void logic_imm(uint32_t ibase, uint32_t rbase, int rd, int rn, uint32_t v)
{
    int32_t enc = logimm32(v);
    if (enc >= 0) E(logi(ibase, rd, rn, enc));
    else { mov32(RLR, v); E(dp_reg(rbase, rd, rn, RLR, 0, 0)); }
}

static void flush_icache(void *a, void *b) { __builtin___clear_cache((char *)a, (char *)b); }

/* ------------------------------------------------------------------ */
/* Registros del invitado                                              */

/* fuente: devuelve el registro del ARM (31 = WZR para x0) */
static int src(int g, int tmp)
{
    if (g == 0) return ZR;
    if (HR[g] >= 0) return HR[g];
    E(ldr_w_imm(tmp, RCPU, XOFF(g)));
    return tmp;
}
/* fuente que nunca es 31 (para add inmediato, cmp inmediato, bases) */
static int srcn(int g, int tmp)
{
    if (g == 0) { E(0x52800000u | (uint32_t)tmp); return tmp; }
    return src(g, tmp);
}
/* destino: registro donde calcular (rd = 32 -> x0, no se llama) */
static int dst(int g) { return HR[g] >= 0 ? HR[g] : T0; }
static void dst_end(int g, int r) { if (HR[g] < 0) E(str_w_imm(r, RCPU, XOFF(g))); }
static void set_reg(int g, int r)
{
    if (g == 0 || g == 32) return;
    if (HR[g] >= 0) movr(HR[g], r);
    else E(str_w_imm(r, RCPU, XOFF(g)));
}
/* usa T1 si el registro está en memoria: T0 puede llevar un destino de salto */
static void set_imm(int g, uint32_t v)
{
    int d;
    if (g == 0 || g == 32) return;
    d = HR[g] >= 0 ? HR[g] : T1;
    mov32(d, v);
    dst_end(g, d);
}

/* ------------------------------------------------------------------ */
/* Stubs fuera de línea                                                */

enum { S_MEM, S_EXIT, S_BUDGET };
typedef struct stub {
    int type;
    uint32_t *site;      /* instrucción a parchear (b.cond o b)  */
    uint32_t *resume;    /* S_MEM: vuelta                         */
    uint32_t pc;         /* pc de la instrucción / destino        */
    uint32_t kind;       /* S_MEM: tipo de acceso                 */
    int rd;              /* S_MEM carga: registro del invitado    */
    int vreg;            /* S_MEM almacén: registro con el valor  */
    int cond;            /* S_MEM: el sitio es b.cond / cbnz      */
} stub;
static stub stubs[MAX_BLOCK * 16];
static int nstubs;

/* J_STOP: el bloque no cabe en el presupuesto que queda */
#define STOP_BUDGET 100u

#define K_SIZE(k) ((k) & 3)
#define K_SIGN 4
#define K_STORE 8

static uint32_t *lookup(uint32_t pc)
{
    uint32_t o = pc - RV_RAM_BASE, v;
    if (o < RV_RAM_SIZE) v = ramtab[o >> 1];
    else {
        o = pc - RV_FLASH_BASE;
        if (o >= RV_XFLASH_SIZE) return 0;
        v = flashtab[o >> 1];
    }
    return v ? code_base + v / 4 : 0;
}

/* Ciclos de más al saltar a target (ver RV_FLASH_JUMP en rv32.h) */
static rv_cpu *jcpu;
static uint32_t xfer_cost(uint32_t target)
{
    uint32_t n = target - RV_FLASH_BASE < RV_XFLASH_SIZE ? RV_FLASH_JUMP : 0;
    rv_insn t;
    if ((target & 2) && rv_decode_pc(jcpu, target, &t) >= 0 && t.step == 2) n++;
    return n;
}

static void sub_budget(uint32_t n)
{
    if (n) E(addsub_imm(1, 0, 1, RBUD, RBUD, n));
}

/* Escritura de byte o media palabra: RV_SUBSTORE décimas de ciclo de media
   (como SUBSTORE en rv32.c) */
static void emit_substore(void)
{
#ifndef RV_ONE_CYCLE
    uint32_t *site;
    E(ldr_w_imm(T0, RCPU, SFRACOFF));
    E(addsub_imm(0, 0, 0, T0, T0, RV_SUBSTORE));
    E(addsub_imm(1, 1, 0, ZR, T0, 10));          /* cmp w16, #10 */
    site = code_ptr; E(0);                       /* b.lo fin     */
    E(addsub_imm(1, 0, 0, T0, T0, 10));
    sub_budget(1);
    *site = bcond_to(site, code_ptr, C_LO);
    E(str_w_imm(T0, RCPU, SFRACOFF));
#endif
}

/* salto directo a pc: encadenado si ya está traducido */
static void exit_to(uint32_t pc)
{
    uint32_t *t = lookup(pc);
    if (t) { E(b_to(code_ptr, t)); stats.links++; return; }
    stubs[nstubs].type = S_EXIT;
    stubs[nstubs].site = code_ptr;
    stubs[nstubs].pc = pc;
    nstubs++;
    E(0);   /* se rellena al emitir el stub */
}

/* ------------------------------------------------------------------ */
/* Accesos a memoria                                                   */

/* T0 = dirección = x[rs1] + imm */
static void addr_t0(int rs1, int32_t imm)
{
    if (rs1 == 0) { mov32(T0, (uint32_t)imm); return; }
    addi32(T0, src(rs1, T0), imm);
}

static void emit_load(uint32_t pc, int rd, int rs1, int32_t imm, int size_log, int sign)
{
    static const uint32_t ops[3][2] = { { LDRBw, LDRSBw }, { LDRHw, LDRSHw }, { LDRw, LDRw } };
    int d;
    stub *s;
    if (rd == 32) return;                    /* lw x0: sin efecto */
    addr_t0(rs1, imm);
    E(logi(EORi, T0, T0, logimm32(0x20000000u)));
    E(logi(ANDSi, ZR, T0, logimm32(0xFFF80000u | ((1u << size_log) - 1))));
    s = &stubs[nstubs++];
    s->type = S_MEM; s->site = code_ptr; s->cond = 1; s->pc = pc;
    s->kind = (uint32_t)size_log | (sign ? K_SIGN : 0); s->rd = rd;
    E(0);                                    /* b.ne stub */
    d = dst(rd);
    E(ldst_reg(ops[size_log][sign], d, RRAM, T0));
    dst_end(rd, d);
    s->resume = code_ptr;
}

static void emit_store(uint32_t pc, int rs2, int rs1, int32_t imm, int size_log)
{
    static const uint32_t ops[3] = { STRBw, STRHw, STRw };
    int v;
    stub *s;
    addr_t0(rs1, imm);
    v = src(rs2, T1);
    E(logi(EORi, T0, T0, logimm32(0x20000000u)));
    E(logi(ANDSi, ZR, T0, logimm32(0xFFF80000u | ((1u << size_log) - 1))));
    s = &stubs[nstubs++];
    s->type = S_MEM; s->site = code_ptr; s->cond = 1; s->pc = pc;
    s->kind = (uint32_t)size_log | K_STORE; s->vreg = v; s->rd = 0;
    E(0);                                    /* b.ne stub */
    E(bfm(UBFMw, RLR, T0, CODEMAP_SH, 31));  /* lsr w30, w16, #4 */
    E(ldst_reg(LDRBw, RLR, RMAP, RLR));      /* ldrb w30, [x22, w30, uxtw] */
    {   /* cbnz w30, stub (segundo sitio que va al mismo stub) */
        stub *s2 = &stubs[nstubs++];
        *s2 = *s;
        s2->site = code_ptr; s2->cond = 2;
        E(0);
        E(ldst_reg(ops[size_log], v, RRAM, T0));
        s->resume = s2->resume = code_ptr;
    }
}

/* ------------------------------------------------------------------ */
/* Traducción de un bloque                                             */


/* Devuelve 1 si la instrucción terminó el bloque, 0 si sigue, -1 si no se
   sabe traducir (el bloque acaba antes de ella). */
static int translate_insn(uint32_t pc, int op, const rv_insn *in)
{
    int rd = in->rd, a = in->rs1, b = in->rs2, d, ra, rb;
    int32_t imm = in->imm;
    uint32_t next = pc + 2u * in->step;

#define DST_BEGIN() do { if (rd == 32) return 0; d = dst(rd); } while (0)
#define DST_END()   dst_end(rd, d)

    switch (op) {
    case OP_LI:
        set_imm(rd, (uint32_t)imm);
        return 0;
    case OP_ADDI:
        if (rd == 32) return 0;
        if (a == 0) { set_imm(rd, (uint32_t)imm); return 0; }
        d = dst(rd); addi32(d, src(a, T0), imm); DST_END();
        return 0;
    case OP_SLTI: case OP_SLTIU:
        DST_BEGIN();
        ra = srcn(a, T0);
        if (imm >= 0) E(addsub_imm(1, 1, 0, ZR, ra, (uint32_t)imm));
        else E(addsub_imm(0, 1, 0, ZR, ra, (uint32_t)-imm));
        E(csel(CSINCw, d, ZR, ZR, op == OP_SLTI ? C_GE : C_HS));    /* cset lt / lo */
        DST_END();
        return 0;
    case OP_XORI: case OP_ORI: case OP_ANDI:
        DST_BEGIN();
        ra = src(a, T0);
        if (op == OP_XORI) logic_imm(EORi, EORr, d, ra, (uint32_t)imm);
        else if (op == OP_ORI) logic_imm(ORRi, ORRr, d, ra, (uint32_t)imm);
        else logic_imm(ANDi, ANDr, d, ra, (uint32_t)imm);
        DST_END();
        return 0;
    case OP_SLLI: DST_BEGIN(); E(bfm(UBFMw, d, src(a, T0), (32 - imm) & 31, 31 - imm)); DST_END(); return 0;
    case OP_SRLI: DST_BEGIN(); E(bfm(UBFMw, d, src(a, T0), imm, 31)); DST_END(); return 0;
    case OP_SRAI: DST_BEGIN(); E(bfm(SBFMw, d, src(a, T0), imm, 31)); DST_END(); return 0;

    case OP_ADD: case OP_SUB: case OP_XOR: case OP_OR: case OP_AND:
    case OP_ANDN: case OP_ORN: case OP_XNOR: {
        static const uint32_t base[] = { ADDr, SUBr, EORr, ORRr, ANDr, BICr, ORNr, EONr };
        int k = op == OP_ADD ? 0 : op == OP_SUB ? 1 : op == OP_XOR ? 2 : op == OP_OR ? 3 :
                op == OP_AND ? 4 : op == OP_ANDN ? 5 : op == OP_ORN ? 6 : 7;
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(base[k], d, ra, rb, 0, 0));
        DST_END();
        return 0;
    }
    case OP_SLL: case OP_SRL: case OP_SRA: case OP_ROR:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp2(op == OP_SLL ? LSLV : op == OP_SRL ? LSRV : op == OP_SRA ? ASRV : RORV, d, ra, rb));
        DST_END();
        return 0;
    case OP_ROL:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(SUBr, T1, ZR, rb, 0, 0));
        E(dp2(RORV, d, ra, T1));
        DST_END();
        return 0;
    case OP_RORI:
        DST_BEGIN();
        ra = src(a, T0);
        E(0x13800000u | ((uint32_t)ra << 16) | ((uint32_t)(imm & 31) << 10) | ((uint32_t)ra << 5) | (uint32_t)d);
        DST_END();
        return 0;
    case OP_SLT: case OP_SLTU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(SUBSr, ZR, ra, rb, 0, 0));
        E(csel(CSINCw, d, ZR, ZR, op == OP_SLT ? C_GE : C_HS));
        DST_END();
        return 0;
    case OP_SH1ADD: case OP_SH2ADD: case OP_SH3ADD:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(ADDr, d, rb, ra, 0, op == OP_SH1ADD ? 1 : op == OP_SH2ADD ? 2 : 3));
        DST_END();
        return 0;

    case OP_MUL:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(0x1B007C00u | ((uint32_t)rb << 16) | ((uint32_t)ra << 5) | (uint32_t)d);
        DST_END();
        return 0;
    case OP_MULH: case OP_MULHU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E((op == OP_MULH ? 0x9B207C00u : 0x9BA07C00u) | ((uint32_t)rb << 16) | ((uint32_t)ra << 5) | T0);
        E(bfm(UBFMx, d, T0, 32, 63));        /* lsr xd, x16, #32 */
        DST_END();
        return 0;
    case OP_MULHSU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(bfm(SBFMx, T0, ra, 0, 31));         /* sxtw x16, wa */
        movr(T1, rb);                         /* w17 = wb (x17 sin signo) */
        if (rb == T1) E(dp_reg(ORRr, T1, ZR, T1, 0, 0));
        E(0x9B007C00u | ((uint32_t)T1 << 16) | ((uint32_t)T0 << 5) | T0);   /* mul x16, x16, x17 */
        E(bfm(UBFMx, d, T0, 32, 63));
        DST_END();
        return 0;
    case OP_DIV: case OP_DIVU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp2(op == OP_DIV ? SDIV : UDIV, T0, ra, rb));
        E(dp_reg(ANDSr, ZR, rb, rb, 0, 0));                 /* tst wb, wb */
        E(csel(CSINVw, d, T0, ZR, C_NE));                   /* b==0 -> -1 */
        DST_END();
        return 0;
    case OP_REM: case OP_REMU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp2(op == OP_REM ? SDIV : UDIV, RLR, ra, rb));
        E(0x1B008000u | ((uint32_t)rb << 16) | ((uint32_t)ra << 10) | ((uint32_t)RLR << 5) | (uint32_t)d);
        DST_END();
        return 0;

    case OP_CLZ: DST_BEGIN(); E(dp1(CLZw, d, src(a, T0))); DST_END(); return 0;
    case OP_CTZ: DST_BEGIN(); E(dp1(RBITw, T0, src(a, T0))); E(dp1(CLZw, d, T0)); DST_END(); return 0;
    case OP_MAX: case OP_MAXU: case OP_MIN: case OP_MINU:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(SUBSr, ZR, ra, rb, 0, 0));
        E(csel(CSELw, d, ra, rb, op == OP_MAX ? C_GT : op == OP_MAXU ? C_HI : op == OP_MIN ? C_LT : C_LO));
        DST_END();
        return 0;
    case OP_SEXTB: DST_BEGIN(); E(bfm(SBFMw, d, src(a, T0), 0, 7)); DST_END(); return 0;
    case OP_SEXTH: DST_BEGIN(); E(bfm(SBFMw, d, src(a, T0), 0, 15)); DST_END(); return 0;
    case OP_REV8: DST_BEGIN(); E(dp1(REVw, d, src(a, T0))); DST_END(); return 0;
    case OP_BREV8: DST_BEGIN(); E(dp1(RBITw, T0, src(a, T0))); E(dp1(REVw, d, T0)); DST_END(); return 0;

    case OP_BCLR: case OP_BSET: case OP_BINV:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(0x52800020u | RLR);                           /* mov w30, #1 */
        E(dp2(LSLV, RLR, RLR, rb));
        E(dp_reg(op == OP_BCLR ? BICr : op == OP_BSET ? ORRr : EORr, d, ra, RLR, 0, 0));
        DST_END();
        return 0;
    case OP_BEXT:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(dp2(LSRV, T0, ra, rb));
        E(logi(ANDi, d, T0, logimm32(1)));
        DST_END();
        return 0;
    case OP_BCLRI: DST_BEGIN(); E(logi(ANDi, d, src(a, T0), logimm32(~(1u << (imm & 31))))); DST_END(); return 0;
    case OP_BSETI: DST_BEGIN(); E(logi(ORRi, d, src(a, T0), logimm32(1u << (imm & 31)))); DST_END(); return 0;
    case OP_BINVI: DST_BEGIN(); E(logi(EORi, d, src(a, T0), logimm32(1u << (imm & 31)))); DST_END(); return 0;
    case OP_BEXTI: DST_BEGIN(); E(bfm(UBFMw, d, src(a, T0), imm & 31, imm & 31)); DST_END(); return 0;
    case OP_PACK:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(bfm(UBFMw, T0, ra, 0, 15));                       /* uxth */
        E(dp_reg(ORRr, d, T0, rb, 0, 16));
        DST_END();
        return 0;
    case OP_PACKH:
        DST_BEGIN();
        ra = src(a, T0); rb = src(b, T1);
        E(bfm(UBFMw, T0, ra, 0, 7));
        E(bfm(UBFMw, T1, rb, 0, 7));
        E(dp_reg(ORRr, d, T0, T1, 0, 8));
        DST_END();
        return 0;

    case OP_LB:  emit_load(pc, rd, a, imm, 0, 1); return 0;
    case OP_LBU: emit_load(pc, rd, a, imm, 0, 0); return 0;
    case OP_LH:  emit_load(pc, rd, a, imm, 1, 1); return 0;
    case OP_LHU: emit_load(pc, rd, a, imm, 1, 0); return 0;
    case OP_LW:  emit_load(pc, rd, a, imm, 2, 0); return 0;
    case OP_SB:  emit_store(pc, b, a, imm, 0); emit_substore(); return 0;
    case OP_SH:  emit_store(pc, b, a, imm, 1); emit_substore(); return 0;
    case OP_SW:  emit_store(pc, b, a, imm, 2); return 0;

    case OP_BEQ: case OP_BNE: case OP_BLT: case OP_BGE: case OP_BLTU: case OP_BGEU: case OP_BFAR: {
        static const int8_t cc[8] = { C_EQ, C_NE, -1, -1, C_LT, C_GE, C_LO, C_HS };
        int cond;
        uint32_t target;
        if (op == OP_BFAR) { cond = cc[in->rd & 7]; target = (uint32_t)imm; }
        else {
            cond = op == OP_BEQ ? C_EQ : op == OP_BNE ? C_NE : op == OP_BLT ? C_LT :
                   op == OP_BGE ? C_GE : op == OP_BLTU ? C_LO : C_HS;
            target = pc + 2u * (uint32_t)imm;
        }
        ra = src(a, T0); rb = src(b, T1);
        E(dp_reg(SUBSr, ZR, ra, rb, 0, 0));
        /* El BTB de una entrada del Hazard3 (ver RV_BTB en rv32.h y BR_TAKEN
           en rv32.c): solo los saltos hacia atrás entran en él. */
        if (op != OP_BFAR && target < pc) {
            uint32_t fl = target - RV_FLASH_BASE < RV_XFLASH_SIZE ? RV_FLASH_JUMP : 0;
            uint32_t *s_taken, *s_skip;
            s_taken = code_ptr; E(0);                       /* b.cond tomado    */
#ifndef RV_ONE_CYCLE
            E(ldr_w_imm(T0, RCPU, BTBOFF));                 /* no tomado: si    */
            mov32(T1, pc);                                  /* estaba en el BTB, */
            E(dp_reg(SUBSr, ZR, T0, T1, 0, 0));             /* 1 más y se vacía  */
            s_skip = code_ptr; E(0);
            sub_budget(1);
            E(str_w_imm(ZR, RCPU, BTBOFF));
            *s_skip = bcond_to(s_skip, code_ptr, C_NE);
#endif
            exit_to(next);
            *s_taken = bcond_to(s_taken, code_ptr, cond);
#ifndef RV_ONE_CYCLE
            E(ldr_w_imm(T0, RCPU, BTBOFF));                 /* tomado: si no     */
            mov32(T1, pc);                                  /* estaba, 1 más (y  */
            E(dp_reg(SUBSr, ZR, T0, T1, 0, 0));             /* el destino sin    */
            s_skip = code_ptr; E(0);                        /* alinear) y entra  */
            sub_budget(1 + xfer_cost(target) - fl);
            E(str_w_imm(T1, RCPU, BTBOFF));
            *s_skip = bcond_to(s_skip, code_ptr, C_EQ);
            sub_budget(fl);
#endif
            exit_to(target);
        } else {
            uint32_t *s_taken = code_ptr; E(0);
            exit_to(next);
            *s_taken = bcond_to(s_taken, code_ptr, cond);
#ifndef RV_ONE_CYCLE
            sub_budget(1 + xfer_cost(target));
#endif
            exit_to(target);
        }
        return 1;
    }
    case OP_JAL: case OP_JALFAR: {
        uint32_t target = op == OP_JAL ? pc + 2u * (uint32_t)imm : (uint32_t)imm;
        set_imm(rd, next);
        sub_budget(xfer_cost(target));
        exit_to(target);
        return 1;
    }
    case OP_JALR:   /* el destino no se sabe: se supone en la misma memoria */
        addi32(T0, srcn(a, T0), imm);
        E(logi(ANDi, T0, T0, logimm32(0xfffffffeu)));
        set_imm(rd, next);
        sub_budget(pc - RV_FLASH_BASE < RV_XFLASH_SIZE ? RV_FLASH_JUMP : 0);
        E(b_to(code_ptr, rt_ind));
        return 1;

    case OP_FENCE:
        return 0;

    case OP_CUSTOM:   /* servicio: se llama sin salir del código traducido */
        if (!jcpu->custom) return -1;
        if (jcpu->tus_svc && ((uint32_t)imm & 0xfffu) == jcpu->tus_svc) {
            /* time_us en línea: ciclos desde tus_base = J_TUSK - presupuesto */
            E(ldr_x_imm(T0, RCPU, JOFF(J_TUSK)));
            E(dp2(SUBr | SF64, T0, T0, RBUD));
            E(ldr_w_imm(T1, RCPU, TUSOFF(tus_div)));
            E(dp2(UDIV | SF64, T0, T0, T1));
            E(ldr_w_imm(T1, RCPU, TUSOFF(tus_max)));
            E(dp2(SUBSr | SF64, ZR, T0, T1));                /* cmp x16, x17 */
            E(csel(CSELw | SF64, T0, T1, T0, C_HI));
            E(ldr_w_imm(T1, RCPU, TUSOFF(tus_t)));
            E(dp2(ADDr, T0, T0, T1));
            set_reg(10, T0);
            sub_budget(jcpu->tus_extra);
            stats.fasttime++;
            exit_to(next);
            return 1;
        }
        mov32(T0, (uint32_t)imm & 0xfffu);
        mov32(T1, pc);
        E(bl_to(code_ptr, rt_custom));
        exit_to(next);
        return 1;

    case OP_CMPUSH: {
        uint32_t m = in->aux, off = 4;
        while (m) {
            int i = 31 - __builtin_clz(m);
            m &= ~(1u << i);
            emit_store(pc, i, 2, -(int32_t)off, 2);
            off += 4;
        }
        addi32(HR[2], HR[2], -imm);
        return 0;
    }
    case OP_CMPOP: case OP_CMPOPRET: case OP_CMPOPRETZ: {
        uint32_t m = in->aux;
        int32_t off = imm - 4;
        while (m) {
            int i = 31 - __builtin_clz(m);
            m &= ~(1u << i);
            emit_load(pc, i, 2, off, 2, 0);
            off -= 4;
        }
        addi32(HR[2], HR[2], imm);
        if (op == OP_CMPOP) return 0;
        if (op == OP_CMPOPRETZ) set_imm(10, 0);
        E(logi(ANDi, T0, HR[1], logimm32(0xfffffffeu)));
        sub_budget(pc - RV_FLASH_BASE < RV_XFLASH_SIZE ? RV_FLASH_JUMP : 0);
        E(b_to(code_ptr, rt_ind));
        return 1;
    }
    case OP_CMMVSA01:
        movr(T0, HR[10]); movr(T1, HR[11]);
        set_reg(a, T0); set_reg(b, T1);
        return 0;
    case OP_CMMVA01S:
        ra = src(a, T0); rb = src(b, T1);
        movr(T0, ra); movr(T1, rb);
        set_reg(10, T0); set_reg(11, T1);
        return 0;

    default:
        return -1;   /* lo ejecuta el intérprete */
    }
#undef DST_BEGIN
#undef DST_END
}

static void mark_code(uint32_t pc, uint32_t len)
{
    uint32_t o = pc - RV_RAM_BASE, i;
    if (o >= RV_RAM_SIZE) return;
    for (i = o; i < o + len && i < RV_RAM_SIZE; i += 2) {
        codemap[i >> CODEMAP_SH] = 1;
        codebits[i >> 4] |= (uint8_t)(1u << ((i >> 1) & 7));
    }
}

/* ¿hay instrucciones traducidas en [o, o+size)? */
static int is_code(uint32_t o, uint32_t size)
{
    uint32_t i;
    for (i = o & ~1u; i < o + size; i += 2)
        if (codebits[i >> 4] & (1u << ((i >> 1) & 7))) return 1;
    return 0;
}

static void set_entry(uint32_t pc, uint32_t *host)
{
    uint32_t o = pc - RV_RAM_BASE, v = (uint32_t)((host - code_base) * 4);
    if (o < RV_RAM_SIZE) ramtab[o >> 1] = v;
    else flashtab[(pc - RV_FLASH_BASE) >> 1] = v;
}

static void emit_stubs(uint32_t block_pc, uint32_t *budget_site, uint32_t ninsn)
{
    int i;
    for (i = 0; i < nstubs; i++) {
        stub *s = &stubs[i];
        uint32_t *here = code_ptr;
        if (s->type == S_EXIT) {
            *s->site = b_to(s->site, here);
            mov32(RLR, s->pc);
            E(str_w_imm(RLR, RCPU, JOFF(J_PC)));
            E(0x10000000u | (((uint32_t)((s->site - code_ptr) * 4) & 3) << 29) |
              ((((uint32_t)((s->site - code_ptr) * 4) >> 2) & 0x7ffff) << 5) | RLR);   /* adr x30, site */
            E(str_x_imm(RLR, RCPU, JOFF(J_LINK)));
            E(b_to(code_ptr, rt_exit));
        } else {   /* S_MEM: puede haber dos sitios que apuntan al mismo stub */
            int j;
            if (s->site == 0) continue;
            for (j = i; j < nstubs; j++) {
                stub *t = &stubs[j];
                if (t->type != S_MEM || t->site == 0 || t->resume != s->resume || t->pc != s->pc ||
                    t->kind != s->kind)
                    continue;
                if (t->cond == 1) *t->site = bcond_to(t->site, here, C_NE);
                else *t->site = cbz_to(t->site, here, 1, RLR);
                if (j != i) t->site = 0;
            }
            E(logi(EORi, T0, T0, logimm32(0x20000000u)));
            if (s->kind & K_STORE) {
                if (s->vreg != T1) movr(T1, s->vreg);
            }
            mov32(RLR, s->pc);
            E(str_w_imm(RLR, RCPU, JOFF(J_PC)));
            E(0x52800000u | (s->kind << 5) | RLR);
            E(str_w_imm(RLR, RCPU, JOFF(J_KIND)));
            E(bl_to(code_ptr, rt_mem));
            if (!(s->kind & K_STORE)) set_reg(s->rd, T0);
            E(b_to(code_ptr, s->resume));
        }
    }
    /* stub del presupuesto */
    *budget_site = bcond_to(budget_site, code_ptr, C_LE);
    (void)ninsn;
    mov32(RLR, block_pc);
    E(str_w_imm(RLR, RCPU, JOFF(J_PC)));
    E(str_x_imm(ZR, RCPU, JOFF(J_LINK)));
    E(0x52800000u | (STOP_BUDGET << 5) | RLR);
    E(str_x_imm(RLR, RCPU, JOFF(J_STOP)));
    E(b_to(code_ptr, rt_exit));
}

/* Traduce el bloque de pc; 0 si la primera instrucción no se traduce */
static uint32_t *translate(rv_cpu *c, uint32_t pc)
{
    uint32_t *entry, *subs_site, *budget_site, p = pc, n = 0, cost = 0;
    rv_insn in;

    if ((uint32_t)(code_end - code_ptr) * 4 < CODE_MARGIN) jit_flush(c);
    jcpu = c;
    entry = code_ptr;
    nstubs = 0;
    /* Entra si queda presupuesto, aunque el bloque cueste más (la deuda
       pasa al siguiente trozo): un bloque con divisiones puede pasar de
       mil ciclos. */
    E(addsub_imm(1, 1, 1, ZR, RBUD, 0));   /* cmp x21, #0      */
    budget_site = code_ptr; E(0);     /* b.le stub        */
    subs_site = code_ptr; E(0);       /* sub x21, x21, #ciclos */

    for (;;) {
        uint32_t *save = code_ptr;
        int saved_stubs = nstubs, op = rv_decode_pc(c, p, &in), r;
        if (op < 0) r = -1;
        else r = translate_insn(p, op, &in);
        if (r < 0) {
            code_ptr = save; nstubs = saved_stubs;
            if (n == 0) { code_ptr = entry; return 0; }
            exit_to(p);
            break;
        }
        mark_code(p, 2u * in.step);
        n++;
        cost += (uint32_t)rv_cycles(c, p, op, &in);   /* ciclos del Hazard3 */
        p += 2u * in.step;          /* aux no siempre es el pc siguiente (Zcmp) */
        if (r > 0) break;
        if (n >= MAX_BLOCK || cost >= 4000) { exit_to(p); break; }
    }
    *subs_site = addsub_imm(1, 0, 1, RBUD, RBUD, cost);
    emit_stubs(pc, budget_site, cost);
    flush_icache(entry, code_ptr);
    set_entry(pc, entry);
    if (jit_trace) jit_trace('T', pc, n);
    stats.blocks++;
    stats.code_bytes = (uint32_t)((code_ptr - code_dyn) * 4);
    return entry;
}

/* ------------------------------------------------------------------ */
/* Rutinas fijas: entrada, salida, camino lento de memoria, indirectos  */

static int64_t jit_mem(rv_cpu *c, uint32_t a, uint32_t v);
static int64_t jit_custom(rv_cpu *c, uint32_t n, uint32_t pc, int64_t budget);

static void build_routines(void)
{
    static const int8_t saved[18] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 18, 30 };
    int g, i;
    uint32_t *p;

    code_ptr = code_base + 4;     /* desplazamiento 0 = "no traducido" */

    /* entrada: void enter(rv_cpu *c, void *target) */
    jit_enter = (void (*)(rv_cpu *, void *))(void *)code_ptr;
    E(0xA9BA7BFDu);                                  /* stp x29, x30, [sp, #-96]! */
    E(stp_x(19, 20, 31, 16));
    E(stp_x(21, 22, 31, 32));
    E(stp_x(23, 24, 31, 48));
    E(stp_x(25, 26, 31, 64));
    E(stp_x(27, 28, 31, 80));
    E(0xAA0003E0u | (0u << 16) | RCPU);              /* mov x19, x0 */
    E(0xAA0003E0u | (1u << 16) | T1);                /* mov x17, x1 */
    E(ldr_x_imm(RRAM, RCPU, JOFF(J_RAMPTR)));
    E(ldr_x_imm(RBUD, RCPU, JOFF(J_BUDGET)));
    E(ldr_x_imm(RMAP, RCPU, JOFF(J_CODEMAP)));
    for (g = 1; g < 32; g++)
        if (HR[g] >= 0) E(ldr_w_imm(HR[g], RCPU, XOFF(g)));
    E(0xD61F0000u | (T1 << 5));                      /* br x17 */

    /* salida: guarda los registros del invitado y vuelve a C */
    rt_exit = code_ptr;
    for (g = 1; g < 32; g++)
        if (HR[g] >= 0) E(str_w_imm(HR[g], RCPU, XOFF(g)));
    E(str_x_imm(RBUD, RCPU, JOFF(J_BUDGET)));
    E(ldp_x(19, 20, 31, 16));
    E(ldp_x(21, 22, 31, 32));
    E(ldp_x(23, 24, 31, 48));
    E(ldp_x(25, 26, 31, 64));
    E(ldp_x(27, 28, 31, 80));
    E(0xA8C67BFDu);                                  /* ldp x29, x30, [sp], #96 */
    E(0xD65F03C0u);                                  /* ret */

    /* camino lento de memoria: w16 = dirección, w17 = valor; J_PC, J_KIND */
    rt_mem = code_ptr;
    for (i = 0; i < 18; i += 2) E(stp_x(saved[i], saved[i + 1], RCPU, (int32_t)JOFF(J_SAVE + i)));
    E(0xAA0003E0u | (RCPU << 16) | 0);               /* mov x0, x19 */
    movr(1, T0);
    movr(2, T1);
    E(ldr_x_imm(T0, RCPU, JOFF(J_HELPER)));
    E(0xD63F0000u | (T0 << 5));                      /* blr x16 */
    p = code_ptr; E(0);                              /* tbnz x0, #63, fallo */
    movr(T0, 0);
    for (i = 0; i < 18; i += 2) E(ldp_x(saved[i], saved[i + 1], RCPU, (int32_t)JOFF(J_SAVE + i)));
    E(0xD65F03C0u);                                  /* ret */
    *p = 0xB7F80000u | (((uint32_t)(code_ptr - p) & 0x3fff) << 5);   /* tbnz x0, #63 */
    for (i = 0; i < 18; i += 2) E(ldp_x(saved[i], saved[i + 1], RCPU, (int32_t)JOFF(J_SAVE + i)));
    E(b_to(code_ptr, rt_exit));

    /* servicio custom-0: w16 = n, w17 = pc.  Los registros del invitado van
       a rv_cpu.x[] (el servicio los lee y escribe allí); jit_custom devuelve
       el presupuesto y deja J_KIND = 1 si hay que salir al despachador
       (J_PC ya puesto). */
    rt_custom = code_ptr;
    for (g = 1; g < 32; g++)
        if (HR[g] >= 0) E(str_w_imm(HR[g], RCPU, XOFF(g)));
    E(str_x_imm(RLR, RCPU, JOFF(J_SAVE + 17)));
    E(0xAA0003E0u | (RCPU << 16) | 0);               /* mov x0, x19 */
    movr(1, T0);
    movr(2, T1);
    E(0xAA0003E0u | (RBUD << 16) | 3);               /* mov x3, x21 */
    {
        uint64_t f = (uint64_t)(uintptr_t)jit_custom;
        E(0xD2800000u | ((uint32_t)(f & 0xffff) << 5) | T0);                     /* movz x16 */
        for (i = 1; i < 4; i++)
            E(0xF2800000u | ((uint32_t)i << 21) | ((uint32_t)((f >> (16 * i)) & 0xffff) << 5) | T0);
    }
    E(0xD63F0000u | (T0 << 5));                      /* blr x16 */
    E(0xAA0003E0u | (0u << 16) | RBUD);              /* mov x21, x0 */
    for (g = 1; g < 32; g++)
        if (HR[g] >= 0) E(ldr_w_imm(HR[g], RCPU, XOFF(g)));
    E(ldr_x_imm(RLR, RCPU, JOFF(J_SAVE + 17)));
    E(ldr_w_imm(T0, RCPU, JOFF(J_KIND)));
    p = code_ptr; E(0);                              /* cbnz w16, salir */
    E(0xD65F03C0u);                                  /* ret */
    *p = cbz_to(p, code_ptr, 1, T0);
    E(str_x_imm(ZR, RCPU, JOFF(J_LINK)));
    E(b_to(code_ptr, rt_exit));

    /* salto indirecto: w16 = destino (en la RAM o en la flash ejecutable) */
    rt_ind = code_ptr;
    {
        uint32_t *look, *q, *f1, *f2;
        E(logi(EORi, T1, T0, logimm32(0x20000000u)));
        E(logi(ANDSi, ZR, T1, logimm32(0xFFF80001u)));
        p = code_ptr; E(0);                          /* b.ne flash */
        E(bfm(UBFMw, T1, T1, 1, 31));                /* lsr w17, w17, #1 */
        look = code_ptr;
        E(ldr_x_imm(RLR, RCPU, JOFF(J_RAMTAB)));
        E(0xB8605800u | (T1 << 16) | (RLR << 5) | T1);   /* ldr w17, [x30, w17, uxtw #2] */
        q = code_ptr; E(0);                          /* cbz w17, lento */
        E(ldr_x_imm(RLR, RCPU, JOFF(J_CODEBASE)));
        E(0x8B000000u | (T1 << 16) | (RLR << 5) | RLR);   /* add x30, x30, x17 */
        E(0xD61F0000u | (RLR << 5));                 /* br x30 */
        /* flash: 0x1000_0000 + o, o par y < RV_XFLASH_SIZE -> flashtab[o/2] */
        *p = bcond_to(p, code_ptr, C_NE);
        E(logi(EORi, T1, T0, logimm32(0x10000000u)));
        E(logi(ANDSi, ZR, T1, logimm32(1)));
        f1 = code_ptr; E(0);                         /* b.ne lento */
        mov32(RLR, RV_XFLASH_SIZE);
        E(dp_reg(SUBSr, ZR, T1, RLR, 0, 0));
        f2 = code_ptr; E(0);                         /* b.hs lento */
        E(bfm(UBFMw, T1, T1, 1, 31));                /* lsr w17, w17, #1 */
        mov32(RLR, NRAMH);
        E(dp_reg(ADDr, T1, T1, RLR, 0, 0));
        E(b_to(code_ptr, look));
        *q = cbz_to(q, code_ptr, 0, T1);
        *f1 = bcond_to(f1, code_ptr, C_NE);
        *f2 = bcond_to(f2, code_ptr, C_HS);
    }
    E(str_w_imm(T0, RCPU, JOFF(J_PC)));
    E(str_x_imm(ZR, RCPU, JOFF(J_LINK)));
    E(b_to(code_ptr, rt_exit));

    code_dyn = code_ptr;
    flush_icache(code_base, code_ptr);
}

/* ------------------------------------------------------------------ */
/* Camino lento en C                                                   */

static int64_t mem_trap(rv_cpu *c, uint32_t cause, uint32_t a, uint32_t pc)
{
    if (rv_take_trap(c, cause, a, pc)) c->jitf[J_PC] = rv_get_pc(c);
    else { c->jitf[J_STOP] = RV_FAULT; c->jitf[J_PC] = pc; }
    return -1;
}

static uint32_t insn_len(rv_cpu *c, uint32_t pc)
{
    uint32_t o = pc - RV_RAM_BASE, h;
    if (o < RV_RAM_SIZE) h = c->ram[o];
    else h = c->flash[pc - RV_FLASH_BASE];
    return (h & 3) == 3 ? 4 : 2;
}

static int64_t jit_mem(rv_cpu *c, uint32_t a, uint32_t v)
{
    uint32_t k = (uint32_t)c->jitf[J_KIND], pc = (uint32_t)c->jitf[J_PC];
    uint32_t size = 1u << K_SIZE(k), o;
    int st = (k & K_STORE) != 0;
    stats.slowmem++;
    const uint8_t *p;

    if (a & (size - 1)) return mem_trap(c, st ? 6 : 4, a, pc);
    o = a - RV_RAM_BASE;
    if (o < RV_RAM_SIZE) {
        uint8_t *w = c->ram + o;
        if (st) {
            if (size == 1) *w = (uint8_t)v;
            else if (size == 2) memcpy(w, &v, 2);
            else memcpy(w, &v, 4);
            c->res_valid = 0;
            if (codemap[o >> CODEMAP_SH] && is_code(o, size)) {   /* escrito sobre código traducido */
                if (jit_trace) jit_trace('F', pc, a);
                jit_flush(c);
                c->jitf[J_PC] = pc + insn_len(c, pc);
                return -1;
            }
            return 0;
        }
        p = w;
    } else {
        o = a - RV_FLASH_BASE;
        if (o >= RV_FLASH_SIZE) return mem_trap(c, st ? 7 : 5, a, pc);
        if (st) return mem_trap(c, 7, a, pc);
        p = c->flash + o;
    }
    if (size == 1) return (k & K_SIGN) ? (int64_t)(uint32_t)(int32_t)(int8_t)*p : *p;
    if (size == 2) {
        uint16_t h;
        memcpy(&h, p, 2);
        return (k & K_SIGN) ? (int64_t)(uint32_t)(int32_t)(int16_t)h : h;
    }
    {
        uint32_t w;
        memcpy(&w, p, 4);
        return w;
    }
}

/* Servicio custom-0 desde el código traducido.  instret se pone al día
   para el servicio (time_us lo usa) y se deja como estaba: la cuenta la
   hace jit_run al salir, con el presupuesto, que se baja con los ciclos que
   cobre el servicio (como L_CUSTOM en rv32.c).  El bloque acaba en la
   instrucción custom, así que el presupuesto ya la incluye. */
static int64_t jit_custom(rv_cpu *c, uint32_t n, uint32_t pc, int64_t budget)
{
    uint64_t i0 = c->instret, i1;
    uint32_t fl = stats.flushes, next = pc + insn_len(c, pc);
    int r;
    stats.customs++;
    c->jitf[J_KIND] = 0;
    c->instret = i1 = i0 + (uint64_t)((int64_t)c->jitf[J_BUDGET] - budget);
    rv_set_pc(c, pc);
    r = c->custom(c, (int)n);
    budget -= (int64_t)(c->instret - i1);
    c->instret = i0;
    if (r) {                                     /* el servicio pide parar */
        c->jitf[J_STOP] = RV_STOPPED;
        c->jitf[J_PC] = next;
        c->jitf[J_KIND] = 1;
    } else if (rv_get_pc(c) != pc) {             /* cambió el pc */
        c->jitf[J_PC] = rv_get_pc(c);
        c->jitf[J_KIND] = 1;
    } else if (stats.flushes != fl) {            /* vació la caché de código */
        c->jitf[J_PC] = next;
        c->jitf[J_KIND] = 1;
    }
    return budget;
}

/* ------------------------------------------------------------------ */
/* API                                                                 */

void jit_flush(rv_cpu *c)
{
    (void)c;
    memset(ramtab, 0, NRAMH * 4);
    memset(flashtab, 0, NFLASHH * 4);
    memset(codemap, 0, CODEMAP_N);
    memset(codebits, 0, RV_RAM_SIZE / 16);
    code_ptr = code_dyn;
    stats.flushes++;
}

void jit_invalidate_range(rv_cpu *c, uint32_t addr, uint32_t len)
{
    uint32_t o = addr - RV_RAM_BASE, i;
    rv_invalidate_range(c, addr, len);
    if (!len || o >= RV_RAM_SIZE) return;
    if (len > RV_RAM_SIZE - o) len = RV_RAM_SIZE - o;
    for (i = o >> CODEMAP_SH; i <= (o + len - 1) >> CODEMAP_SH; i++)
        if (codemap[i]) { jit_flush(c); return; }
}

int jit_init(rv_cpu *c)
{
    uintptr_t base;
    void *mem = rv_host_alloc(CODE_SIZE + 4096);
    /* flashtab va justo detrás de ramtab: rt_ind busca las dos con J_RAMTAB */
    ramtab = (uint32_t *)rv_host_alloc((NRAMH + NFLASHH) * 4);
    flashtab = ramtab ? ramtab + NRAMH : 0;
    codemap = (uint8_t *)rv_host_alloc(CODEMAP_N);
    codebits = (uint8_t *)rv_host_alloc(RV_RAM_SIZE / 16);
    if (!mem || !ramtab || !flashtab || !codemap || !codebits) return -1;
    base = ((uintptr_t)mem + 4095) & ~(uintptr_t)4095;
    code_base = (uint32_t *)base;
    code_end = code_base + CODE_SIZE / 4;
    build_routines();
    c->jitf[J_RAMTAB] = (uint64_t)(uintptr_t)ramtab;
    c->jitf[J_CODEBASE] = (uint64_t)(uintptr_t)code_base;
    c->jitf[J_RAMPTR] = (uint64_t)(uintptr_t)c->ram;
    c->jitf[J_CODEMAP] = (uint64_t)(uintptr_t)codemap;
    c->jitf[J_HELPER] = (uint64_t)(uintptr_t)jit_mem;
    jit_flush(c);
    stats.flushes = 0;
    return 0;
}

const jit_stats *jit_get_stats(void) { return &stats; }

int jit_run(rv_cpu *c, int32_t budget)
{
    int64_t left = budget;
    uint32_t pc;

    rv_poll_irq(c);
    pc = rv_get_pc(c);
    while (left > 0) {
        uint32_t *host = lookup(pc);
        if (!host) host = translate(c, pc);
        if (!host) {                                   /* lo hace el intérprete */
            int r;
            rv_set_pc(c, pc);
            rv_invalidate(c, pc);
            if (jit_trace) jit_trace('I', pc, 0);
            {
                uint64_t i0 = c->instret;
                r = rv_run(c, 1);
                left -= (int64_t)(c->instret - i0);
            }
            stats.interp++;
            pc = rv_get_pc(c);
            if (r != RV_BUDGET) return r;
            continue;
        }
        c->jitf[J_BUDGET] = (uint64_t)left;
        c->jitf[J_TUSK] = c->instret + (uint64_t)left - c->tus_base;
        c->jitf[J_LINK] = 0;
        c->jitf[J_STOP] = 0;
        stats.exits++;
        jit_enter(c, host);
        c->instret += (uint64_t)(left - (int64_t)c->jitf[J_BUDGET]);
        left = (int64_t)c->jitf[J_BUDGET];
        pc = (uint32_t)c->jitf[J_PC];
        if (jit_trace) jit_trace('X', pc, (uint32_t)c->jitf[J_LINK]);
        if (c->jitf[J_STOP] == STOP_BUDGET) break;
        if (c->jitf[J_STOP]) { rv_set_pc(c, pc); return (int)c->jitf[J_STOP]; }
        if (c->jitf[J_LINK] && left > 0) {             /* encadenar el salto */
            uint32_t *site = (uint32_t *)(uintptr_t)c->jitf[J_LINK];
            uint32_t gen = stats.flushes, *t = lookup(pc);
            if (!t) t = translate(c, pc);
            /* translate() puede haber vaciado la caché: el sitio ya no vale */
            if (t && gen == stats.flushes) {
                *site = b_to(site, t);
                flush_icache(site, site + 1);
                stats.links++;
            }
        }
    }
    rv_set_pc(c, pc);
    return RV_BUDGET;
}

#endif /* __aarch64__ */
