/*
 * rv32.c -- intérprete RV32IMAC + Zicsr/Zifencei/Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp.
 * Ver rv32.h.  Implementación propia a partir de la especificación RISC-V y
 * de la especificación ZX-V (CC BY 4.0); no deriva del emulador oficial.
 */
#include "rv32.h"

/* Memoria a cero; cada plataforma (PC, Circle) la implementa. */
void *rv_host_alloc(size_t n);
void  rv_host_free(void *p);

#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

typedef uint32_t u32a __attribute__((may_alias));
typedef uint16_t u16a __attribute__((may_alias));
typedef int16_t  s16a __attribute__((may_alias));

#define NRAM   (RV_RAM_SIZE / 2u)
#define NFLASH (RV_XFLASH_SIZE / 2u)

/* Las escrituras a x0 van a x[32] */
#define RD(r) ((uint8_t)((r) ? (r) : 32))

#define CSR_MSTATUS  0x300
#define CSR_MISA     0x301
#define CSR_MIE      0x304
#define CSR_MTVEC    0x305
#define CSR_MEPC     0x341
#define CSR_MCAUSE   0x342
#define CSR_MTVAL    0x343
#define CSR_MIP      0x344
#define MSTATUS_MIE  0x8u
#define MSTATUS_MPIE 0x80u
#define MSTATUS_MPP  0x1800u

#include "rv32_ops.h"

/* ------------------------------------------------------------------ */
/* Direcciones <-> entradas                                            */

static uint32_t pc_of(const rv_cpu *c, const rv_insn *ip)
{
    if (ip >= c->dram && ip <= c->dram + NRAM)
        return RV_RAM_BASE + (uint32_t)(ip - c->dram) * 2u;
    return RV_FLASH_BASE + (uint32_t)(ip - c->dflash) * 2u;
}

static inline rv_insn *ip_of(rv_cpu *c, uint32_t a)
{
    uint32_t o = a - RV_RAM_BASE;
    if (o < RV_RAM_SIZE) return c->dram + (o >> 1);
    o = a - RV_FLASH_BASE;
    if (o < RV_XFLASH_SIZE) return c->dflash + (o >> 1);
    return 0;
}

static int fetch16(rv_cpu *c, uint32_t a, uint32_t *h)
{
    uint32_t o = a - RV_RAM_BASE;
    if (o < RV_RAM_SIZE) { *h = *(const u16a *)(c->ram + o); return 0; }
    o = a - RV_FLASH_BASE;
    if (o < RV_XFLASH_SIZE) { *h = *(const u16a *)(c->flash + o); return 0; }
    return -1;
}

/* ------------------------------------------------------------------ */
/* Memoria: caminos lentos                                             */

static uint32_t load_slow(rv_cpu *c, uint32_t a, int size, int sgn, uint32_t *out)
{
    const uint8_t *p;
    uint32_t o;
    if (a & (uint32_t)(size - 1)) return 4;            /* desalineada   */
    o = a - RV_RAM_BASE;
    if (o < RV_RAM_SIZE) p = c->ram + o;
    else {
        o = a - RV_FLASH_BASE;
        if (o >= RV_FLASH_SIZE) return 5;              /* fallo de acceso */
        p = c->flash + o;
    }
    if (size == 1) *out = sgn ? (uint32_t)(int32_t)*(const int8_t *)p : *p;
    else if (size == 2) *out = sgn ? (uint32_t)(int32_t)*(const s16a *)p : *(const u16a *)p;
    else *out = *(const u32a *)p;
    return 0;
}

static void inval_ram(rv_cpu *c, uint32_t o, uint32_t size)
{
    uint32_t i = (o >= 2 ? o - 2 : 0) >> 1, last = (o + size - 1) >> 1;
    for (; i <= last; i++) c->dram[i].op = c->lbl_decode;
}

static uint32_t store_slow(rv_cpu *c, uint32_t a, int size, uint32_t v)
{
    uint32_t o;
    uint8_t *p;
    if (a & (uint32_t)(size - 1)) return 6;
    o = a - RV_RAM_BASE;
    if (o >= RV_RAM_SIZE) return 7;
    p = c->ram + o;
    if (size == 1) *p = (uint8_t)v;
    else if (size == 2) *(u16a *)p = (uint16_t)v;
    else *(u32a *)p = v;
    if (c->codepage_ram[o >> 12]) inval_ram(c, o, (uint32_t)size);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Excepciones, interrupciones y CSR                                   */

static int take_trap(rv_cpu *c, uint32_t cause, uint32_t tval, uint32_t epc)
{
    uint32_t tv = c->csr[CSR_MTVEC], ms, base;
    rv_insn *n;
    c->cause = cause;
    c->tval = tval;
    c->res_valid = 0;
    if (!tv) return 0;                                 /* sin manejador */
    c->csr[CSR_MEPC] = epc;
    c->csr[CSR_MCAUSE] = cause;
    c->csr[CSR_MTVAL] = tval;
    ms = c->csr[CSR_MSTATUS];
    ms = (ms & ~(MSTATUS_MPIE | MSTATUS_MIE)) |
         ((ms & MSTATUS_MIE) ? MSTATUS_MPIE : 0) | MSTATUS_MPP;
    c->csr[CSR_MSTATUS] = ms;
    base = tv & ~3u;
    if ((tv & 3) == 1 && (cause & 0x80000000u)) base += 4u * (cause & 0x7fffffffu);
    n = ip_of(c, base);
    if (!n) return 0;
    c->ip = n;
    return 1;
}

static inline int irq_pending(const rv_cpu *c)
{
    return (c->csr[CSR_MSTATUS] & MSTATUS_MIE) && (c->csr[CSR_MIP] & c->csr[CSR_MIE]);
}

static void take_irq(rv_cpu *c)
{
    uint32_t p = c->csr[CSR_MIP] & c->csr[CSR_MIE], n;
    if (p & (1u << 11)) n = 11;
    else if (p & (1u << 3)) n = 3;
    else if (p & (1u << 7)) n = 7;
    else n = (uint32_t)__builtin_ctz(p);
    take_trap(c, 0x80000000u | n, 0, pc_of(c, c->ip));
}

void (*rv_csr_hook)(const rv_cpu *c, int write, uint32_t n, uint32_t v);

static uint32_t csr_read_(const rv_cpu *c, uint32_t n);
#ifdef RV_STATS
extern uint64_t rvs_insn;
#endif
static uint32_t csr_read(const rv_cpu *c, uint32_t n)
{
    uint32_t v = csr_read_(c, n);
    if (rv_csr_hook) rv_csr_hook(c, 0, n, v);
    return v;
}

static uint32_t csr_read_(const rv_cpu *c, uint32_t n)
{
    switch (n) {
#ifdef RV_STATS
    case 0xB02: case 0xC02:                            /* instrucciones de verdad (solo en el PC) */
        return (uint32_t)rvs_insn;
    case 0xB00: case 0xC00:
#else
    case 0xB00: case 0xC00: case 0xB02: case 0xC02:
#endif
        return (uint32_t)c->instret;
    case 0xB80: case 0xC80: case 0xB82: case 0xC82:
        return (uint32_t)(c->instret >> 32);
    case 0xF11: case 0xF12: case 0xF13: case 0xF14:
        return 0;
    case CSR_MISA:
        return 0x40001105u;                            /* RV32 A C I M  */
    default:
        return c->csr[n & 0xfff];
    }
}

static void csr_write(rv_cpu *c, uint32_t n, uint32_t v)
{
    if (rv_csr_hook) rv_csr_hook(c, 1, n, v);
    if ((n >> 10) == 3) return;                        /* solo lectura  */
    if (n == CSR_MSTATUS) v = (v & (MSTATUS_MIE | MSTATUS_MPIE)) | MSTATUS_MPP;
    c->csr[n & 0xfff] = v;
}

/* ------------------------------------------------------------------ */
/* Decodificador                                                       */

static int32_t sx(uint32_t v, int bits)
{
    return (int32_t)(v << (32 - bits)) >> (32 - bits);
}

/* Salto relativo: si el destino está en la misma región, se guarda como
   desplazamiento en entradas; si no, como dirección absoluta. */
static int rel(rv_insn *ip, uint32_t pc, uint32_t target, int near_op, int far_op)
{
    int same;
    if (pc - RV_RAM_BASE < RV_RAM_SIZE) same = (target - RV_RAM_BASE) < RV_RAM_SIZE;
    else same = (target - RV_FLASH_BASE) < RV_XFLASH_SIZE;
    if (same && !(target & 1)) {
        ip->imm = (int32_t)(target - pc) / 2;
        return near_op;
    }
    ip->imm = (int32_t)target;
    return far_op;
}

static int dec32(rv_insn *ip, uint32_t in, uint32_t pc)
{
    uint32_t opc = in & 0x7f, rd = (in >> 7) & 31, f3 = (in >> 12) & 7,
             rs1 = (in >> 15) & 31, rs2 = (in >> 20) & 31, f7 = in >> 25;
    int32_t iI = (int32_t)in >> 20;

    if ((in & 0x1f) == 0x1f) goto ill;                 /* 48 bits o más */
    ip->rd = RD(rd);
    ip->rs1 = (uint8_t)rs1;
    ip->rs2 = (uint8_t)rs2;

    switch (opc) {
    case 0x37:                                         /* LUI           */
        ip->imm = (int32_t)(in & 0xfffff000u);
        return OP_LI;
    case 0x17:                                         /* AUIPC         */
        ip->imm = (int32_t)(pc + (in & 0xfffff000u));
        return OP_LI;
    case 0x6f: {                                       /* JAL           */
        uint32_t off = ((in >> 31) << 20) | (((in >> 12) & 0xff) << 12) |
                       (((in >> 20) & 1) << 11) | (((in >> 21) & 0x3ff) << 1);
        return rel(ip, pc, pc + (uint32_t)sx(off, 21), OP_JAL, OP_JALFAR);
    }
    case 0x67:                                         /* JALR          */
        if (f3) break;
        ip->imm = iI;
        return OP_JALR;
    case 0x63: {                                       /* ramas         */
        static const int8_t t[8] = { OP_BEQ, OP_BNE, -1, -1, OP_BLT, OP_BGE, OP_BLTU, OP_BGEU };
        uint32_t off = ((in >> 31) << 12) | (((in >> 7) & 1) << 11) |
                       (((in >> 25) & 0x3f) << 5) | (((in >> 8) & 0xf) << 1);
        if (t[f3] < 0) break;
        ip->rd = (uint8_t)f3;                          /* para BFAR     */
        return rel(ip, pc, pc + (uint32_t)sx(off, 13), t[f3], OP_BFAR);
    }
    case 0x03: {                                       /* cargas        */
        static const int8_t t[8] = { OP_LB, OP_LH, OP_LW, -1, OP_LBU, OP_LHU, -1, -1 };
        if (t[f3] < 0) break;
        ip->imm = iI;
        return t[f3];
    }
    case 0x23: {                                       /* almacenes     */
        static const int8_t t[8] = { OP_SB, OP_SH, OP_SW, -1, -1, -1, -1, -1 };
        if (t[f3] < 0) break;
        ip->imm = (int32_t)(((uint32_t)((int32_t)in >> 25) << 5) | rd);
        return t[f3];
    }
    case 0x13:                                         /* OP-IMM        */
        ip->imm = iI;
        switch (f3) {
        case 0: return OP_ADDI;
        case 2: return OP_SLTI;
        case 3: return OP_SLTIU;
        case 4: return OP_XORI;
        case 6: return OP_ORI;
        case 7: return OP_ANDI;
        case 1:
            ip->imm = (int32_t)rs2;
            switch (f7) {
            case 0x00: return OP_SLLI;
            case 0x30:
                switch (rs2) {
                case 0: return OP_CLZ;
                case 1: return OP_CTZ;
                case 2: return OP_CPOP;
                case 4: return OP_SEXTB;
                case 5: return OP_SEXTH;
                }
                break;
            case 0x24: return OP_BCLRI;
            case 0x34: return OP_BINVI;
            case 0x14: return OP_BSETI;
            case 0x04: if (rs2 == 0x0f) return OP_ZIP; break;
            }
            break;
        case 5: {
            uint32_t i12 = in >> 20;
            if (i12 == 0x287) return OP_ORCB;
            if (i12 == 0x698) return OP_REV8;
            if (i12 == 0x687) return OP_BREV8;
            if (i12 == 0x08f) return OP_UNZIP;
            ip->imm = (int32_t)rs2;
            switch (f7) {
            case 0x00: return OP_SRLI;
            case 0x20: return OP_SRAI;
            case 0x30: return OP_RORI;
            case 0x24: return OP_BEXTI;
            }
            break;
        }
        }
        break;
    case 0x33:                                         /* OP            */
        switch (f7) {
        case 0x00: {
            static const int8_t t[8] = { OP_ADD, OP_SLL, OP_SLT, OP_SLTU, OP_XOR, OP_SRL, OP_OR, OP_AND };
            return t[f3];
        }
        case 0x20:
            switch (f3) {
            case 0: return OP_SUB;
            case 5: return OP_SRA;
            case 7: return OP_ANDN;
            case 6: return OP_ORN;
            case 4: return OP_XNOR;
            }
            break;
        case 0x01: {
            static const int8_t t[8] = { OP_MUL, OP_MULH, OP_MULHSU, OP_MULHU, OP_DIV, OP_DIVU, OP_REM, OP_REMU };
            return t[f3];
        }
        case 0x10:
            switch (f3) {
            case 2: return OP_SH1ADD;
            case 4: return OP_SH2ADD;
            case 6: return OP_SH3ADD;
            }
            break;
        case 0x05:
            switch (f3) {
            case 4: return OP_MIN;
            case 5: return OP_MINU;
            case 6: return OP_MAX;
            case 7: return OP_MAXU;
            }
            break;
        case 0x30:
            if (f3 == 1) return OP_ROL;
            if (f3 == 5) return OP_ROR;
            break;
        case 0x24:
            if (f3 == 1) return OP_BCLR;
            if (f3 == 5) return OP_BEXT;
            break;
        case 0x34: if (f3 == 1) return OP_BINV; break;
        case 0x14: if (f3 == 1) return OP_BSET; break;
        case 0x04:
            if (f3 == 4) return OP_PACK;               /* zext.h si rs2 = 0 */
            if (f3 == 7) return OP_PACKH;
            break;
        }
        break;
    case 0x0f:                                         /* MISC-MEM      */
        if (f3 == 0) return OP_FENCE;
        if (f3 == 1) return OP_FENCEI;
        break;
    case 0x73:                                         /* SYSTEM        */
        if (f3 == 0) {
            if (in == 0x00000073u) return OP_ECALL;
            if (in == 0x00100073u) return OP_EBREAK;
            if (in == 0x30200073u) return OP_MRET;
            if (in == 0x10500073u) return OP_WFI;
            break;
        } else {
            static const int8_t t[8] = { -1, OP_CSRRW, OP_CSRRS, OP_CSRRC, -1, OP_CSRRWI, OP_CSRRSI, OP_CSRRCI };
            if (t[f3] < 0) break;
            ip->imm = (int32_t)(in >> 20);
            return t[f3];
        }
    case 0x2f:                                         /* A             */
        if (f3 != 2) break;
        switch (in >> 27) {
        case 0x02: if (rs2) break; return OP_LR;
        case 0x03: return OP_SC;
        case 0x01: return OP_AMOSWAP;
        case 0x00: return OP_AMOADD;
        case 0x04: return OP_AMOXOR;
        case 0x0c: return OP_AMOAND;
        case 0x08: return OP_AMOOR;
        case 0x10: return OP_AMOMIN;
        case 0x14: return OP_AMOMAX;
        case 0x18: return OP_AMOMINU;
        case 0x1c: return OP_AMOMAXU;
        }
        break;
    case 0x0b:                                         /* custom-0      */
        ip->imm = iI;
        return OP_CUSTOM;
    }
ill:
    ip->aux = in;
    return OP_ILLEGAL;
}

static uint8_t sreg(uint32_t i) { return (uint8_t)(i < 2 ? 8 + i : 16 + i); }

static int dec_zcmp(rv_insn *ip, uint32_t h)
{
    uint32_t k = (h >> 8) & 0x1f;
    if (k == 0x18 || k == 0x1a || k == 0x1c || k == 0x1e) {
        uint32_t rlist = (h >> 4) & 15, spimm = (h >> 2) & 3, ns, mask, i, n;
        if (rlist < 4) goto ill;
        ns = rlist == 15 ? 12 : rlist - 4;
        mask = 1u << 1;
        for (i = 0; i < ns; i++) mask |= 1u << sreg(i);
        n = 1 + ns;
        ip->aux = mask;
        ip->imm = (int32_t)(((n * 4 + 15) & ~15u) + spimm * 16);
        return k == 0x18 ? OP_CMPUSH : k == 0x1a ? OP_CMPOP :
               k == 0x1c ? OP_CMPOPRETZ : OP_CMPOPRET;
    }
    if (((h >> 10) & 7) == 3) {
        uint32_t f = (h >> 5) & 3;
        ip->rs1 = sreg((h >> 7) & 7);
        ip->rs2 = sreg((h >> 2) & 7);
        if (f == 1) {
            if (ip->rs1 == ip->rs2) goto ill;
            return OP_CMMVSA01;
        }
        if (f == 3) return OP_CMMVA01S;
    }
ill:
    ip->aux = h;
    return OP_ILLEGAL;
}

static int dec16(rv_insn *ip, uint32_t h, uint32_t pc)
{
    uint32_t q = h & 3, f3 = h >> 13;
    uint32_t rdf = (h >> 7) & 31, rs2f = (h >> 2) & 31;
    uint8_t rp1 = (uint8_t)(8 + ((h >> 7) & 7)), rp2 = (uint8_t)(8 + ((h >> 2) & 7));
    int32_t imm6 = sx(((h >> 7) & 0x20) | ((h >> 2) & 31), 6);

    switch (q) {
    case 0:
        switch (f3) {
        case 0: {                                      /* c.addi4spn    */
            uint32_t u = (((h >> 11) & 3) << 4) | (((h >> 7) & 15) << 6) |
                         (((h >> 6) & 1) << 2) | (((h >> 5) & 1) << 3);
            if (!u) break;
            ip->rd = rp2; ip->rs1 = 2; ip->imm = (int32_t)u;
            return OP_ADDI;
        }
        case 2: case 6: {                              /* c.lw / c.sw   */
            uint32_t u = (((h >> 10) & 7) << 3) | (((h >> 6) & 1) << 2) | (((h >> 5) & 1) << 6);
            ip->rs1 = rp1; ip->imm = (int32_t)u;
            if (f3 == 2) { ip->rd = rp2; return OP_LW; }
            ip->rs2 = rp2;
            return OP_SW;
        }
        case 4: {                                      /* Zcb           */
            uint32_t sub = (h >> 10) & 7, b6 = (h >> 6) & 1, b5 = (h >> 5) & 1;
            ip->rs1 = rp1;
            switch (sub) {
            case 0: ip->rd = rp2; ip->imm = (int32_t)(b6 | (b5 << 1)); return OP_LBU;
            case 1: ip->rd = rp2; ip->imm = (int32_t)(b5 << 1); return b6 ? OP_LH : OP_LHU;
            case 2: ip->rs2 = rp2; ip->imm = (int32_t)(b6 | (b5 << 1)); return OP_SB;
            case 3: if (b6) break; ip->rs2 = rp2; ip->imm = (int32_t)(b5 << 1); return OP_SH;
            }
            break;
        }
        }
        break;

    case 1:
        switch (f3) {
        case 0:                                        /* c.addi / c.nop */
            ip->rd = RD(rdf); ip->rs1 = (uint8_t)rdf; ip->imm = imm6;
            return OP_ADDI;
        case 1: case 5: {                              /* c.jal / c.j   */
            uint32_t off = (((h >> 12) & 1) << 11) | (((h >> 11) & 1) << 4) |
                           (((h >> 9) & 3) << 8) | (((h >> 8) & 1) << 10) |
                           (((h >> 7) & 1) << 6) | (((h >> 6) & 1) << 7) |
                           (((h >> 3) & 7) << 1) | (((h >> 2) & 1) << 5);
            ip->rd = f3 == 1 ? 1 : 32;
            return rel(ip, pc, pc + (uint32_t)sx(off, 12), OP_JAL, OP_JALFAR);
        }
        case 2:                                        /* c.li          */
            ip->rd = RD(rdf); ip->imm = imm6;
            return OP_LI;
        case 3:
            if (rdf == 2) {                            /* c.addi16sp    */
                uint32_t v = (((h >> 12) & 1) << 9) | (((h >> 6) & 1) << 4) |
                             (((h >> 5) & 1) << 6) | (((h >> 3) & 3) << 7) | (((h >> 2) & 1) << 5);
                if (!v) break;
                ip->rd = 2; ip->rs1 = 2; ip->imm = sx(v, 10);
                return OP_ADDI;
            } else {                                   /* c.lui         */
                uint32_t v = (((h >> 12) & 1) << 17) | (((h >> 2) & 31) << 12);
                if (!v) break;
                ip->rd = RD(rdf); ip->imm = sx(v, 18);
                return OP_LI;
            }
        case 4: {
            uint32_t sub = (h >> 10) & 3, f2 = (h >> 5) & 3;
            ip->rd = rp1; ip->rs1 = rp1;
            if (sub < 2) {                             /* c.srli/c.srai */
                if (h & 0x1000) break;
                ip->imm = (int32_t)((h >> 2) & 31);
                return sub ? OP_SRAI : OP_SRLI;
            }
            if (sub == 2) { ip->imm = imm6; return OP_ANDI; }
            ip->rs2 = rp2;
            if (!(h & 0x1000)) {
                static const int8_t t[4] = { OP_SUB, OP_XOR, OP_OR, OP_AND };
                return t[f2];
            }
            if (f2 == 2) return OP_MUL;                /* c.mul (Zcb)   */
            if (f2 == 3) {
                switch ((h >> 2) & 7) {
                case 0: ip->imm = 0xff; return OP_ANDI;     /* c.zext.b */
                case 1: return OP_SEXTB;                    /* c.sext.b */
                case 2: ip->rs2 = 0; return OP_PACK;        /* c.zext.h */
                case 3: return OP_SEXTH;                    /* c.sext.h */
                case 5: ip->imm = -1; return OP_XORI;       /* c.not    */
                }
            }
            break;
        }
        case 6: case 7: {                              /* c.beqz/c.bnez */
            uint32_t off = (((h >> 12) & 1) << 8) | (((h >> 10) & 3) << 3) |
                           (((h >> 5) & 3) << 6) | (((h >> 3) & 3) << 1) | (((h >> 2) & 1) << 5);
            ip->rs1 = rp1; ip->rs2 = 0;
            ip->rd = (uint8_t)(f3 == 6 ? 0 : 1);       /* funct3 para BFAR */
            return rel(ip, pc, pc + (uint32_t)sx(off, 9), f3 == 6 ? OP_BEQ : OP_BNE, OP_BFAR);
        }
        }
        break;

    case 2:
        switch (f3) {
        case 0:                                        /* c.slli        */
            if (h & 0x1000) break;
            ip->rd = RD(rdf); ip->rs1 = (uint8_t)rdf; ip->imm = (int32_t)rs2f;
            return OP_SLLI;
        case 2: {                                      /* c.lwsp        */
            uint32_t u = (((h >> 12) & 1) << 5) | (((h >> 4) & 7) << 2) | (((h >> 2) & 3) << 6);
            if (!rdf) break;
            ip->rd = (uint8_t)rdf; ip->rs1 = 2; ip->imm = (int32_t)u;
            return OP_LW;
        }
        case 4:
            if (!(h & 0x1000)) {
                if (!rs2f) {                           /* c.jr          */
                    if (!rdf) break;
                    ip->rs1 = (uint8_t)rdf; ip->imm = 0; ip->rd = 32;
                    return OP_JALR;
                }
                ip->rd = RD(rdf); ip->rs1 = 0; ip->rs2 = (uint8_t)rs2f;   /* c.mv */
                return OP_ADD;
            }
            if (!rdf && !rs2f) return OP_EBREAK;
            if (!rs2f) {                               /* c.jalr        */
                ip->rs1 = (uint8_t)rdf; ip->imm = 0; ip->rd = 1;
                return OP_JALR;
            }
            ip->rd = RD(rdf); ip->rs1 = (uint8_t)rdf; ip->rs2 = (uint8_t)rs2f;  /* c.add */
            return OP_ADD;
        case 5:                                        /* Zcmp          */
            return dec_zcmp(ip, h);
        case 6: {                                      /* c.swsp        */
            uint32_t u = (((h >> 9) & 15) << 2) | (((h >> 7) & 3) << 6);
            ip->rs1 = 2; ip->rs2 = (uint8_t)rs2f; ip->imm = (int32_t)u;
            return OP_SW;
        }
        }
        break;
    }
    ip->aux = h;
    return OP_ILLEGAL;
}

/* Decodifica la instrucción de 'pc' en *ip sin tocar las tablas (para el
   JIT).  Devuelve OP_*, o -1 si no se puede leer. */
int rv_decode_pc(rv_cpu *c, uint32_t pc, rv_insn *ip)
{
    uint32_t h, h2 = 0;
    if (fetch16(c, pc, &h)) return -1;
    ip->rd = 32; ip->rs1 = 0; ip->rs2 = 0; ip->imm = 0;
    if ((h & 3) == 3) {
        if (fetch16(c, pc + 2, &h2)) return -1;
        ip->step = 2;
    } else ip->step = 1;
    ip->aux = pc + 2u * ip->step;
    return ip->step == 2 ? dec32(ip, h | (h2 << 16), pc) : dec16(ip, h, pc);
}

int rv_cycles(rv_cpu *c, uint32_t pc, int op, const rv_insn *in)
{
#ifdef RV_ONE_CYCLE
    return 1;
#endif
    switch (op) {
    case OP_LB: case OP_LH: case OP_LW: case OP_LBU: case OP_LHU: {
        /* +1 si la siguiente usa el valor (no como dato de un store) */
        rv_insn n;
        int k = rv_decode_pc(c, pc + 2u * in->step, &n);
        if (k < 0 || in->rd == 32) return 1;
        if (n.rs1 == in->rd) return 2;
        if (n.rs2 == in->rd && k != OP_SB && k != OP_SH && k != OP_SW) return 2;
        return 1;
    }
    /* divu: 19 medidos en la máquina real (ZXV-BENCH, 20-12-2026; la
       documentación dice 18).  div no se ha medido. */
    case OP_DIV: case OP_REM: return 19;
    case OP_DIVU: case OP_REMU: return 19;
    case OP_JAL: case OP_JALFAR: case OP_JALR: case OP_MRET: return 2;
    case OP_ECALL: case OP_EBREAK: return 3;
    case OP_AMOSWAP: case OP_AMOADD: case OP_AMOXOR: case OP_AMOAND: case OP_AMOOR:
    case OP_AMOMIN: case OP_AMOMAX: case OP_AMOMINU: case OP_AMOMAXU: return 4;
    case OP_CMPUSH: case OP_CMPOP: return 1 + __builtin_popcount(in->aux);
    case OP_CMPOPRET: { int n = __builtin_popcount(in->aux); return n == 1 ? 4 : 2 + n; }
    case OP_CMPOPRETZ: return 3 + __builtin_popcount(in->aux);
    case OP_CMMVSA01: case OP_CMMVA01S: return 2;
    }
    return 1;
}

/* Devuelve el número de operación, o -1 si no se puede leer la instrucción. */
static int rv_decode(rv_cpu *c, rv_insn *ip)
{
    uint32_t pc = pc_of(c, ip), h, h2, o;
    int len, k;
    if (fetch16(c, pc, &h)) return -1;
    ip->rd = 32; ip->rs1 = 0; ip->rs2 = 0; ip->imm = 0;
    if ((h & 3) == 3) {
        if (fetch16(c, pc + 2, &h2)) return -1;
        len = 4; ip->step = 2;
    } else {
        len = 2; ip->step = 1;
    }
    ip->aux = pc + (uint32_t)len;                      /* enlace        */
    o = pc - RV_RAM_BASE;
    if (o < RV_RAM_SIZE) {
        c->codepage_ram[o >> 12] = 1;
        c->codepage_ram[(o + (uint32_t)len - 1) >> 12] = 1;
    }
    k = len == 4 ? dec32(ip, h | (h2 << 16), pc) : dec16(ip, h, pc);
    return k;
}

/* ------------------------------------------------------------------ */
/* Bucle de ejecución                                                  */

#ifdef RV_STATS
uint64_t rvs_insn, rvs_xfer_flash, rvs_xfer_ram;
#define STAT_I() (rvs_insn++)
#define STAT_X0() do { if ((uintptr_t)(ip - c->dflash) < (RV_XFLASH_SIZE / 2)) rvs_xfer_flash++; else rvs_xfer_ram++; } while (0)
#else
#define STAT_I() ((void)0)
#define STAT_X0() ((void)0)
#endif
#ifdef RV_ONE_CYCLE
#define STAT_X() STAT_X0()
#else
#define STAT_X() do { budget -= xfer_cycles(c, ip); STAT_X0(); } while (0)
#endif

/* Un salto tomado: el Hazard3 vuelve a leer instrucciones.  +1 si el destino
   es una de 32 bits sin alinear (su documentación); y desde la flash (la ROM)
   RV_FLASH_JUMP más, la espera del XIP: calibrado con el emulador oficial
   (un bucle BASIC, 2026-12-16). */
static inline int32_t xfer_cycles(const rv_cpu *c, const rv_insn *ip)
{
    uintptr_t f = (uintptr_t)(ip - c->dflash);
    int32_t mis = ip->step == 2 && ((f & 1) != 0);
    return f < (RV_XFLASH_SIZE / 2) ? RV_FLASH_JUMP + mis : mis;
}

/* Solo la espera de la flash (un salto que acierta en el BTB) */
static inline int32_t xfer_flash(const rv_cpu *c, const rv_insn *ip)
{
    return (uintptr_t)(ip - c->dflash) < (RV_XFLASH_SIZE / 2) ? RV_FLASH_JUMP : 0;
}

int rv_run(rv_cpu *c, int32_t budget)
{
#define X_LBL(n) &&L_##n,
    static const void *const optab[OP__N] = { RV_OPS(X_LBL) };
    uint32_t *const x = c->x;
    uint8_t *const ram = c->ram;
    rv_insn *ip;
    int32_t budget0 = budget;

    if (UNLIKELY(!c->lbl_decode)) { c->lbl_decode = &&L_DECODE; return RV_BUDGET; }
    if (budget <= 0) return RV_BUDGET;
    if (UNLIKELY(irq_pending(c))) take_irq(c);
    ip = c->ip;
    goto *ip->op;

#define SYNC()     do { c->instret += (uint64_t)(budget0 - budget); budget0 = budget; } while (0)
#define DISPATCH() do { STAT_I(); if (UNLIKELY(--budget <= 0)) goto out; goto *ip->op; } while (0)
#define NEXT()     do { budget -= ip->xc; ip += ip->step; DISPATCH(); } while (0)
#define TRAP(ca, tv) do { uint32_t ca_ = (ca), tv_ = (tv); SYNC(); c->ip = ip; \
        if (!take_trap(c, ca_, tv_, pc_of(c, ip))) return RV_FAULT; \
        ip = c->ip; goto *ip->op; } while (0)
#define JUMP_ABS(t) do { uint32_t t_ = (t); rv_insn *n_ = ip_of(c, t_); budget -= ip->xc; \
        if (UNLIKELY(!n_)) { SYNC(); c->ip = ip; \
            if (!take_trap(c, 1, t_, t_)) return RV_FAULT; \
            ip = c->ip; goto *ip->op; } \
        ip = n_; STAT_X(); DISPATCH(); } while (0)
/* Los saltos condicionales (ver RV_BTB en rv32.h): un BTB de una entrada con
   el último salto hacia atrás tomado.  Si acierta, 1 ciclo; tomado sin estar
   en el BTB, 2 (más el destino sin alinear y la flash); en el BTB pero no
   tomado, 2, y lo vacía. */
#ifdef RV_ONE_CYCLE
#define BR_TAKEN() do { ip += ip->imm; STAT_X0(); DISPATCH(); } while (0)
#define BR_NOT()   NEXT()
#define SUBSTORE() ((void)0)
#define BR_PEN(x) 0
#else
#define BR_TAKEN() do { \
        if (ip->imm < 0) { uint32_t b_ = pc_of(c, ip); \
            if (c->btb == b_) { ip += ip->imm; budget -= xfer_flash(c, ip); STAT_X0(); DISPATCH(); } \
            c->btb = b_; } \
        budget--; ip += ip->imm; STAT_X(); DISPATCH(); } while (0)
#define BR_NOT()   do { if (ip->imm < 0 && c->btb == pc_of(c, ip)) { budget--; c->btb = 0; } NEXT(); } while (0)
/* Escritura de byte o media palabra: RV_SUBSTORE décimas de ciclo de media */
#define BR_PEN(x) (x)
#define SUBSTORE() do { if ((c->sfrac += RV_SUBSTORE) >= 10) { c->sfrac -= 10; budget--; } } while (0)
#endif
#define RS1 x[ip->rs1]
#define RS2 x[ip->rs2]
#define RDST x[ip->rd]
#define IMM ((uint32_t)ip->imm)

L_DECODE: {
        int k = rv_decode(c, ip);
        if (UNLIKELY(k < 0)) { uint32_t pc = pc_of(c, ip); TRAP(1, pc); }
        {
            rv_insn t = *ip;
            ip->xc = (uint8_t)(rv_cycles(c, pc_of(c, ip), k, &t) - 1);
        }
        ip->op = optab[k];
        goto *ip->op;
    }
L_ILLEGAL: TRAP(2, ip->aux);

L_LI:    RDST = IMM; NEXT();
L_ADDI:  RDST = RS1 + IMM; NEXT();
L_SLTI:  RDST = (int32_t)RS1 < ip->imm; NEXT();
L_SLTIU: RDST = RS1 < IMM; NEXT();
L_XORI:  RDST = RS1 ^ IMM; NEXT();
L_ORI:   RDST = RS1 | IMM; NEXT();
L_ANDI:  RDST = RS1 & IMM; NEXT();
L_SLLI:  RDST = RS1 << ip->imm; NEXT();
L_SRLI:  RDST = RS1 >> ip->imm; NEXT();
L_SRAI:  RDST = (uint32_t)((int32_t)RS1 >> ip->imm); NEXT();

L_ADD:   RDST = RS1 + RS2; NEXT();
L_SUB:   RDST = RS1 - RS2; NEXT();
L_SLL:   RDST = RS1 << (RS2 & 31); NEXT();
L_SLT:   RDST = (int32_t)RS1 < (int32_t)RS2; NEXT();
L_SLTU:  RDST = RS1 < RS2; NEXT();
L_XOR:   RDST = RS1 ^ RS2; NEXT();
L_SRL:   RDST = RS1 >> (RS2 & 31); NEXT();
L_SRA:   RDST = (uint32_t)((int32_t)RS1 >> (RS2 & 31)); NEXT();
L_OR:    RDST = RS1 | RS2; NEXT();
L_AND:   RDST = RS1 & RS2; NEXT();

L_MUL:   RDST = RS1 * RS2; NEXT();
L_MULH:  RDST = (uint32_t)(((int64_t)(int32_t)RS1 * (int64_t)(int32_t)RS2) >> 32); NEXT();
L_MULHSU: RDST = (uint32_t)(((int64_t)(int32_t)RS1 * (int64_t)(uint64_t)RS2) >> 32); NEXT();
L_MULHU: RDST = (uint32_t)(((uint64_t)RS1 * RS2) >> 32); NEXT();
L_DIV: {
        int32_t a = (int32_t)RS1, b = (int32_t)RS2;
        RDST = b == 0 ? 0xffffffffu : (a == INT32_MIN && b == -1) ? (uint32_t)a : (uint32_t)(a / b);
        NEXT();
    }
L_DIVU: {
        uint32_t a = RS1, b = RS2;
        RDST = b == 0 ? 0xffffffffu : a / b;
        NEXT();
    }
L_REM: {
        int32_t a = (int32_t)RS1, b = (int32_t)RS2;
        RDST = b == 0 ? (uint32_t)a : (a == INT32_MIN && b == -1) ? 0 : (uint32_t)(a % b);
        NEXT();
    }
L_REMU: {
        uint32_t a = RS1, b = RS2;
        RDST = b == 0 ? a : a % b;
        NEXT();
    }

L_LB: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE, v;
        if (LIKELY(o < RV_RAM_SIZE)) v = (uint32_t)(int32_t)(int8_t)ram[o];
        else { uint32_t e = load_slow(c, a, 1, 1, &v); if (UNLIKELY(e)) TRAP(e, a); }
        RDST = v; NEXT();
    }
L_LBU: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE, v;
        if (LIKELY(o < RV_RAM_SIZE)) v = ram[o];
        else { uint32_t e = load_slow(c, a, 1, 0, &v); if (UNLIKELY(e)) TRAP(e, a); }
        RDST = v; NEXT();
    }
L_LH: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE, v;
        if (LIKELY(o < RV_RAM_SIZE && !(a & 1))) v = (uint32_t)(int32_t)*(const s16a *)(ram + o);
        else { uint32_t e = load_slow(c, a, 2, 1, &v); if (UNLIKELY(e)) TRAP(e, a); }
        RDST = v; NEXT();
    }
L_LHU: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE, v;
        if (LIKELY(o < RV_RAM_SIZE && !(a & 1))) v = *(const u16a *)(ram + o);
        else { uint32_t e = load_slow(c, a, 2, 0, &v); if (UNLIKELY(e)) TRAP(e, a); }
        RDST = v; NEXT();
    }
L_LW: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE, v;
        if (LIKELY(o < RV_RAM_SIZE && !(a & 3))) v = *(const u32a *)(ram + o);
        else { uint32_t e = load_slow(c, a, 4, 0, &v); if (UNLIKELY(e)) TRAP(e, a); }
        RDST = v; NEXT();
    }
L_SB: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE;
        if (LIKELY(o < RV_RAM_SIZE)) {
            ram[o] = (uint8_t)RS2;
            if (UNLIKELY(c->codepage_ram[o >> 12])) inval_ram(c, o, 1);
        } else { uint32_t e = store_slow(c, a, 1, RS2); if (UNLIKELY(e)) TRAP(e, a); }
        SUBSTORE();
        NEXT();
    }
L_SH: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE;
        if (LIKELY(o < RV_RAM_SIZE && !(a & 1))) {
            *(u16a *)(ram + o) = (uint16_t)RS2;
            if (UNLIKELY(c->codepage_ram[o >> 12])) inval_ram(c, o, 2);
        } else { uint32_t e = store_slow(c, a, 2, RS2); if (UNLIKELY(e)) TRAP(e, a); }
        SUBSTORE();
        NEXT();
    }
L_SW: {
        uint32_t a = RS1 + IMM, o = a - RV_RAM_BASE;
        if (LIKELY(o < RV_RAM_SIZE && !(a & 3))) {
            *(u32a *)(ram + o) = RS2;
            if (UNLIKELY(c->codepage_ram[o >> 12])) inval_ram(c, o, 4);
        } else { uint32_t e = store_slow(c, a, 4, RS2); if (UNLIKELY(e)) TRAP(e, a); }
        NEXT();
    }

L_BEQ:  if (RS1 == RS2) BR_TAKEN(); BR_NOT();
L_BNE:  if (RS1 != RS2) BR_TAKEN(); BR_NOT();
L_BLT:  if ((int32_t)RS1 < (int32_t)RS2) BR_TAKEN(); BR_NOT();
L_BGE:  if ((int32_t)RS1 >= (int32_t)RS2) BR_TAKEN(); BR_NOT();
L_BLTU: if (RS1 < RS2) BR_TAKEN(); BR_NOT();
L_BGEU: if (RS1 >= RS2) BR_TAKEN(); BR_NOT();
L_BFAR: {
        uint32_t a = RS1, b = RS2;
        int t;
        switch (ip->rd) {
        case 0:  t = a == b; break;
        case 1:  t = a != b; break;
        case 4:  t = (int32_t)a < (int32_t)b; break;
        case 5:  t = (int32_t)a >= (int32_t)b; break;
        case 6:  t = a < b; break;
        default: t = a >= b; break;
        }
        if (t) {                         /* entre la RAM y la flash: nunca en el BTB */
#ifndef RV_ONE_CYCLE
            budget--;
#endif
            JUMP_ABS(IMM);
        }
        NEXT();
    }
L_JAL:    RDST = ip->aux; budget -= ip->xc; ip += ip->imm; STAT_X(); DISPATCH();
L_JALFAR: RDST = ip->aux; JUMP_ABS(IMM);
L_JALR: {
        uint32_t t = (RS1 + IMM) & ~1u;
        RDST = ip->aux;
        JUMP_ABS(t);
    }

L_FENCE:  NEXT();
L_FENCEI: rv_flush_code(c); NEXT();
L_ECALL:  budget -= BR_PEN(2); TRAP(11, 0);
L_EBREAK: { uint32_t pc = pc_of(c, ip); TRAP(3, pc); }
L_MRET: {
        uint32_t ms = c->csr[CSR_MSTATUS], t = c->csr[CSR_MEPC] & ~1u;
        rv_insn *n;
        ms = (ms & ~MSTATUS_MIE) | ((ms & MSTATUS_MPIE) ? MSTATUS_MIE : 0) | MSTATUS_MPIE | MSTATUS_MPP;
        c->csr[CSR_MSTATUS] = ms;
        n = ip_of(c, t);
        if (UNLIKELY(!n)) JUMP_ABS(t);
        budget -= ip->xc;
        ip = n;
        STAT_X();
        if (UNLIKELY(irq_pending(c))) {
            --budget; SYNC(); c->ip = ip; take_irq(c); ip = c->ip;
            goto *ip->op;
        }
        DISPATCH();
    }
L_WFI:
        if (c->csr[CSR_MIP] & c->csr[CSR_MIE]) NEXT();
        ip += ip->step; --budget; SYNC(); c->ip = ip;
        return RV_WFI;

#define CSR_POST() do { if (UNLIKELY(irq_pending(c))) { \
            ip += ip->step; --budget; SYNC(); c->ip = ip; take_irq(c); ip = c->ip; \
            goto *ip->op; } NEXT(); } while (0)
L_CSRRW: {
        uint32_t n = IMM, v = RS1, old;
        SYNC(); old = csr_read(c, n); csr_write(c, n, v); RDST = old; CSR_POST();
    }
L_CSRRS: {
        uint32_t n = IMM, v = RS1, old;
        SYNC(); old = csr_read(c, n); if (ip->rs1) csr_write(c, n, old | v); RDST = old; CSR_POST();
    }
L_CSRRC: {
        uint32_t n = IMM, v = RS1, old;
        SYNC(); old = csr_read(c, n); if (ip->rs1) csr_write(c, n, old & ~v); RDST = old; CSR_POST();
    }
L_CSRRWI: {
        uint32_t n = IMM, v = ip->rs1, old;
        SYNC(); old = csr_read(c, n); csr_write(c, n, v); RDST = old; CSR_POST();
    }
L_CSRRSI: {
        uint32_t n = IMM, v = ip->rs1, old;
        SYNC(); old = csr_read(c, n); if (v) csr_write(c, n, old | v); RDST = old; CSR_POST();
    }
L_CSRRCI: {
        uint32_t n = IMM, v = ip->rs1, old;
        SYNC(); old = csr_read(c, n); if (v) csr_write(c, n, old & ~v); RDST = old; CSR_POST();
    }

L_LR: {
        uint32_t a = RS1, v, e = load_slow(c, a, 4, 0, &v);
        if (UNLIKELY(e)) TRAP(e, a);
        c->res_addr = a; c->res_valid = 1;
        RDST = v; NEXT();
    }
L_SC: {
        uint32_t a = RS1, r = 1;
        if (c->res_valid && c->res_addr == a) {
            uint32_t e = store_slow(c, a, 4, RS2);
            if (UNLIKELY(e)) TRAP(e, a);
            r = 0;
        }
        c->res_valid = 0;
        RDST = r; NEXT();
    }
#define AMO(expr) { \
        uint32_t a = RS1, v, b, r, e = load_slow(c, a, 4, 0, &v); \
        if (UNLIKELY(e)) TRAP(e == 4 ? 6u : 7u, a); \
        b = RS2; r = (expr); \
        e = store_slow(c, a, 4, r); if (UNLIKELY(e)) TRAP(e, a); \
        RDST = v; NEXT(); }
L_AMOSWAP: AMO(b)
L_AMOADD:  AMO(v + b)
L_AMOXOR:  AMO(v ^ b)
L_AMOAND:  AMO(v & b)
L_AMOOR:   AMO(v | b)
L_AMOMIN:  AMO((int32_t)v < (int32_t)b ? v : b)
L_AMOMAX:  AMO((int32_t)v > (int32_t)b ? v : b)
L_AMOMINU: AMO(v < b ? v : b)
L_AMOMAXU: AMO(v > b ? v : b)

L_SH1ADD: RDST = (RS1 << 1) + RS2; NEXT();
L_SH2ADD: RDST = (RS1 << 2) + RS2; NEXT();
L_SH3ADD: RDST = (RS1 << 3) + RS2; NEXT();

L_ANDN:  RDST = RS1 & ~RS2; NEXT();
L_ORN:   RDST = RS1 | ~RS2; NEXT();
L_XNOR:  RDST = ~(RS1 ^ RS2); NEXT();
L_CLZ:   { uint32_t a = RS1; RDST = a ? (uint32_t)__builtin_clz(a) : 32; NEXT(); }
L_CTZ:   { uint32_t a = RS1; RDST = a ? (uint32_t)__builtin_ctz(a) : 32; NEXT(); }
L_CPOP:  RDST = (uint32_t)__builtin_popcount(RS1); NEXT();
L_MAX:   { uint32_t a = RS1, b = RS2; RDST = (int32_t)a > (int32_t)b ? a : b; NEXT(); }
L_MAXU:  { uint32_t a = RS1, b = RS2; RDST = a > b ? a : b; NEXT(); }
L_MIN:   { uint32_t a = RS1, b = RS2; RDST = (int32_t)a < (int32_t)b ? a : b; NEXT(); }
L_MINU:  { uint32_t a = RS1, b = RS2; RDST = a < b ? a : b; NEXT(); }
L_SEXTB: RDST = (uint32_t)(int32_t)(int8_t)RS1; NEXT();
L_SEXTH: RDST = (uint32_t)(int32_t)(int16_t)RS1; NEXT();
L_ROL:   { uint32_t a = RS1, s = RS2 & 31; RDST = (a << s) | (a >> ((32 - s) & 31)); NEXT(); }
L_ROR:   { uint32_t a = RS1, s = RS2 & 31; RDST = (a >> s) | (a << ((32 - s) & 31)); NEXT(); }
L_RORI:  { uint32_t a = RS1, s = IMM & 31; RDST = (a >> s) | (a << ((32 - s) & 31)); NEXT(); }
L_ORCB: {
        uint32_t a = RS1, r = 0;
        if (a & 0x000000ffu) r |= 0x000000ffu;
        if (a & 0x0000ff00u) r |= 0x0000ff00u;
        if (a & 0x00ff0000u) r |= 0x00ff0000u;
        if (a & 0xff000000u) r |= 0xff000000u;
        RDST = r; NEXT();
    }
L_REV8:  RDST = __builtin_bswap32(RS1); NEXT();

L_BCLR:  RDST = RS1 & ~(1u << (RS2 & 31)); NEXT();
L_BCLRI: RDST = RS1 & ~(1u << (IMM & 31)); NEXT();
L_BEXT:  RDST = (RS1 >> (RS2 & 31)) & 1; NEXT();
L_BEXTI: RDST = (RS1 >> (IMM & 31)) & 1; NEXT();
L_BINV:  RDST = RS1 ^ (1u << (RS2 & 31)); NEXT();
L_BINVI: RDST = RS1 ^ (1u << (IMM & 31)); NEXT();
L_BSET:  RDST = RS1 | (1u << (RS2 & 31)); NEXT();
L_BSETI: RDST = RS1 | (1u << (IMM & 31)); NEXT();

L_PACK:  RDST = (RS1 & 0xffffu) | (RS2 << 16); NEXT();
L_PACKH: RDST = (RS1 & 0xffu) | ((RS2 & 0xffu) << 8); NEXT();
L_BREV8: {
        uint32_t a = RS1;
        a = ((a >> 1) & 0x55555555u) | ((a & 0x55555555u) << 1);
        a = ((a >> 2) & 0x33333333u) | ((a & 0x33333333u) << 2);
        a = ((a >> 4) & 0x0f0f0f0fu) | ((a & 0x0f0f0f0fu) << 4);
        RDST = a; NEXT();
    }
L_ZIP: {
        uint32_t a = RS1, r = 0, i;
        for (i = 0; i < 16; i++)
            r |= (((a >> i) & 1) << (2 * i)) | (((a >> (i + 16)) & 1) << (2 * i + 1));
        RDST = r; NEXT();
    }
L_UNZIP: {
        uint32_t a = RS1, r = 0, i;
        for (i = 0; i < 16; i++)
            r |= (((a >> (2 * i)) & 1) << i) | (((a >> (2 * i + 1)) & 1) << (i + 16));
        RDST = r; NEXT();
    }

L_CMPUSH: {
        uint32_t sp = x[2], a = sp - 4, m = ip->aux;
        while (m) {
            uint32_t i = 31 - (uint32_t)__builtin_clz(m), o = a - RV_RAM_BASE;
            m &= ~(1u << i);
            if (LIKELY(o < RV_RAM_SIZE && !(a & 3))) {
                *(u32a *)(ram + o) = x[i];
                if (UNLIKELY(c->codepage_ram[o >> 12])) inval_ram(c, o, 4);
            } else { uint32_t e = store_slow(c, a, 4, x[i]); if (UNLIKELY(e)) TRAP(e, a); }
            a -= 4;
        }
        x[2] = sp - IMM;
        NEXT();
    }
#define POP_BODY() do { \
        uint32_t sp = x[2], a = sp + IMM - 4, m = ip->aux; \
        while (m) { \
            uint32_t i = 31 - (uint32_t)__builtin_clz(m), o = a - RV_RAM_BASE, v; \
            m &= ~(1u << i); \
            if (LIKELY(o < RV_RAM_SIZE && !(a & 3))) v = *(const u32a *)(ram + o); \
            else { uint32_t e = load_slow(c, a, 4, 0, &v); if (UNLIKELY(e)) TRAP(e, a); } \
            x[i] = v; a -= 4; \
        } \
        x[2] = sp + IMM; } while (0)
L_CMPOP:     POP_BODY(); NEXT();
L_CMPOPRET:  POP_BODY(); JUMP_ABS(x[1] & ~1u);
L_CMPOPRETZ: POP_BODY(); x[10] = 0; JUMP_ABS(x[1] & ~1u);
L_CMMVSA01: { uint32_t a0 = x[10], a1 = x[11]; x[ip->rs1] = a0; x[ip->rs2] = a1; NEXT(); }
L_CMMVA01S: { uint32_t s1 = x[ip->rs1], s2 = x[ip->rs2]; x[10] = s1; x[11] = s2; NEXT(); }

L_CUSTOM: {
        int r;
        if (UNLIKELY(!c->custom)) TRAP(2, 0);
        uint64_t i0;
        SYNC();
        c->ip = ip;
        i0 = c->instret;
        r = c->custom(c, ip->imm);
        if (r) { c->ip = ip + ip->step; c->instret++; return RV_STOPPED; }
        {   /* los ciclos que cobre el servicio (ya están en instret) */
            int32_t x_ = (int32_t)(c->instret - i0);
            budget -= x_; budget0 -= x_;
        }
        NEXT();
    }

out:
    c->ip = ip;
    c->instret += (uint64_t)(budget0 - budget);
    return RV_BUDGET;
}

/* ------------------------------------------------------------------ */

int rv_take_trap(rv_cpu *c, uint32_t cause, uint32_t tval, uint32_t epc)
{
    return take_trap(c, cause, tval, epc);
}

void rv_poll_irq(rv_cpu *c)
{
    if (irq_pending(c)) take_irq(c);
}

void rv_invalidate_range(rv_cpu *c, uint32_t addr, uint32_t len)
{
    uint32_t o = addr - RV_RAM_BASE, p;
    if (!len || o >= RV_RAM_SIZE) return;
    if (len > RV_RAM_SIZE - o) len = RV_RAM_SIZE - o;
    for (p = o >> 12; p <= (o + len - 1) >> 12; p++)
        if (c->codepage_ram[p]) { inval_ram(c, o, len); return; }
}

void rv_invalidate(rv_cpu *c, uint32_t pc)
{
    rv_insn *n = ip_of(c, pc);
    if (n) n->op = c->lbl_decode;
}

void rv_flush_code(rv_cpu *c)
{
    uint32_t i;
    for (i = 0; i <= NRAM; i++) c->dram[i].op = c->lbl_decode;
    for (i = 0; i <= NFLASH; i++) c->dflash[i].op = c->lbl_decode;
}

int rv_set_pc(rv_cpu *c, uint32_t pc)
{
    rv_insn *n = ip_of(c, pc);
    if (!n || (pc & 1)) return -1;
    c->ip = n;
    return 0;
}

uint32_t rv_get_pc(const rv_cpu *c)
{
    return pc_of(c, c->ip);
}

int rv_init(rv_cpu *c)
{
    c->ram = (uint8_t *)rv_host_alloc(RV_RAM_SIZE);
    c->flash = (uint8_t *)rv_host_alloc(RV_FLASH_SIZE);
    c->dram = (rv_insn *)rv_host_alloc((NRAM + 1) * sizeof(rv_insn));
    c->dflash = (rv_insn *)rv_host_alloc((NFLASH + 1) * sizeof(rv_insn));
    if (!c->ram || !c->flash || !c->dram || !c->dflash) return -1;
    c->lbl_decode = 0;
    rv_run(c, 0);                                      /* toma &&L_DECODE */
    rv_flush_code(c);
    c->csr[CSR_MSTATUS] = MSTATUS_MPP;
    c->ip = c->dflash;
    return 0;
}

void rv_free(rv_cpu *c)
{
    rv_host_free(c->ram);
    rv_host_free(c->flash);
    rv_host_free(c->dram);
    rv_host_free(c->dflash);
    c->ram = c->flash = 0;
    c->dram = c->dflash = 0;
}
