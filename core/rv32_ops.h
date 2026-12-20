/* rv32_ops.h -- operaciones decodificadas (compartidas por intérprete y JIT) */
#ifndef RV32_OPS_H
#define RV32_OPS_H
#include "rv32.h"

#define RV_OPS(X) \
 X(DECODE) X(ILLEGAL) \
 X(LI) X(ADDI) X(SLTI) X(SLTIU) X(XORI) X(ORI) X(ANDI) X(SLLI) X(SRLI) X(SRAI) \
 X(ADD) X(SUB) X(SLL) X(SLT) X(SLTU) X(XOR) X(SRL) X(SRA) X(OR) X(AND) \
 X(MUL) X(MULH) X(MULHSU) X(MULHU) X(DIV) X(DIVU) X(REM) X(REMU) \
 X(LB) X(LH) X(LW) X(LBU) X(LHU) X(SB) X(SH) X(SW) \
 X(BEQ) X(BNE) X(BLT) X(BGE) X(BLTU) X(BGEU) X(BFAR) \
 X(JAL) X(JALFAR) X(JALR) \
 X(FENCE) X(FENCEI) X(ECALL) X(EBREAK) X(MRET) X(WFI) \
 X(CSRRW) X(CSRRS) X(CSRRC) X(CSRRWI) X(CSRRSI) X(CSRRCI) \
 X(LR) X(SC) X(AMOSWAP) X(AMOADD) X(AMOXOR) X(AMOAND) X(AMOOR) \
 X(AMOMIN) X(AMOMAX) X(AMOMINU) X(AMOMAXU) \
 X(SH1ADD) X(SH2ADD) X(SH3ADD) \
 X(ANDN) X(ORN) X(XNOR) X(CLZ) X(CTZ) X(CPOP) X(MAX) X(MAXU) X(MIN) X(MINU) \
 X(SEXTB) X(SEXTH) X(ROL) X(ROR) X(RORI) X(ORCB) X(REV8) \
 X(BCLR) X(BCLRI) X(BEXT) X(BEXTI) X(BINV) X(BINVI) X(BSET) X(BSETI) \
 X(PACK) X(PACKH) X(BREV8) X(ZIP) X(UNZIP) \
 X(CMPUSH) X(CMPOP) X(CMPOPRET) X(CMPOPRETZ) X(CMMVSA01) X(CMMVA01S) \
 X(CUSTOM)

#define X_ENUM(n) OP_##n,
enum { RV_OPS(X_ENUM) OP__N };

/* Decodifica sin tocar las tablas del intérprete.  Campos de rv_insn:
   rd (32 = x0), rs1, rs2, imm, aux = pc siguiente, step = 1 o 2 medias palabras.
   Ramas y JAL "cercanos": imm = desplazamiento en medias palabras;
   BFAR/JALFAR: imm = destino absoluto (BFAR: rd = funct3). */
int rv_decode_pc(rv_cpu *c, uint32_t pc, rv_insn *ip);

#endif
