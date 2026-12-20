/* isatest.c -- prueba de instrucciones del perfil ZX-V: aplica cada
   operación a muchos valores y escribe un hash por grupo.  La salida del
   intérprete (PC) es la referencia para el JIT. */
#include <stdint.h>
#ifdef QEMU_REF   /* referencia independiente: QEMU virt (UART 16550 en 0x1000_0000) */
#define zxv_putchar(ch) (*(volatile unsigned char *)0x10000000u = (unsigned char)(ch))
#else
#include "zxvsvc.h"
#endif

typedef uint32_t u32;
typedef int32_t s32;

static void puts_(const char *s) { while (*s) zxv_putchar(*s++); }
static void hex(u32 v)
{
    int i;
    for (i = 28; i >= 0; i -= 4) zxv_putchar("0123456789abcdef"[(v >> i) & 15]);
}
static void line(const char *name, u32 h) { puts_(name); puts_(" "); hex(h); puts_("\n"); }

static u32 seed = 12345;
static u32 rnd(void)
{
    u32 r;
    seed = seed * 1664525u + 1013904223u;
    r = seed;
    switch ((seed >> 28) & 7) {      /* valores especiales a menudo */
    case 0: return 0;
    case 1: return 0xffffffffu;
    case 2: return 0x80000000u;
    case 3: return r & 31;
    case 4: return 0x7fffffffu;
    default: return r ^ (r << 7);
    }
}
static u32 mix(u32 h, u32 v) { return (h ^ v) * 0x01000193u + (h >> 15); }

#define N 4000
#define R(op) __asm__ volatile(op " %0, %1, %2" : "=r"(r) : "r"(a), "r"(b))
#define R1(op) __asm__ volatile(op " %0, %1" : "=r"(r) : "r"(a))
#define RI(op, i) __asm__ volatile(op " %0, %1, " #i : "=r"(r) : "r"(a))

static u32 t_alu(void)
{
    u32 h = 1, i, a, b, r;
    for (i = 0; i < N; i++) {
        a = rnd(); b = rnd();
        R("add"); h = mix(h, r); R("sub"); h = mix(h, r); R("sll"); h = mix(h, r);
        R("slt"); h = mix(h, r); R("sltu"); h = mix(h, r); R("xor"); h = mix(h, r);
        R("srl"); h = mix(h, r); R("sra"); h = mix(h, r); R("or"); h = mix(h, r);
        R("and"); h = mix(h, r);
        RI("addi", -2048); h = mix(h, r); RI("addi", 2047); h = mix(h, r);
        RI("slti", -5); h = mix(h, r); RI("sltiu", 100); h = mix(h, r); RI("sltiu", -1); h = mix(h, r);
        RI("xori", -1); h = mix(h, r); RI("xori", 0x555); h = mix(h, r);
        RI("ori", 0x7f0); h = mix(h, r); RI("andi", -16); h = mix(h, r); RI("andi", 0x3a5); h = mix(h, r);
        RI("slli", 0); h = mix(h, r); RI("slli", 13); h = mix(h, r); RI("slli", 31); h = mix(h, r);
        RI("srli", 1); h = mix(h, r); RI("srli", 31); h = mix(h, r);
        RI("srai", 7); h = mix(h, r); RI("srai", 31); h = mix(h, r);
    }
    return h;
}

static u32 t_mul(void)
{
    u32 h = 2, i, a, b, r;
    for (i = 0; i < N; i++) {
        a = rnd(); b = rnd();
        if ((i & 7) == 0) b = 0;
        if ((i & 15) == 1) { a = 0x80000000u; b = 0xffffffffu; }
        R("mul"); h = mix(h, r); R("mulh"); h = mix(h, r); R("mulhsu"); h = mix(h, r);
        R("mulhu"); h = mix(h, r); R("div"); h = mix(h, r); R("divu"); h = mix(h, r);
        R("rem"); h = mix(h, r); R("remu"); h = mix(h, r);
    }
    return h;
}

static u32 t_bitmanip(void)
{
    u32 h = 3, i, a, b, r;
    for (i = 0; i < N; i++) {
        a = rnd(); b = rnd();
        R("sh1add"); h = mix(h, r); R("sh2add"); h = mix(h, r); R("sh3add"); h = mix(h, r);
        R("andn"); h = mix(h, r); R("orn"); h = mix(h, r); R("xnor"); h = mix(h, r);
        R1("clz"); h = mix(h, r); R1("ctz"); h = mix(h, r); R1("cpop"); h = mix(h, r);
        R("max"); h = mix(h, r); R("maxu"); h = mix(h, r); R("min"); h = mix(h, r); R("minu"); h = mix(h, r);
        R1("sext.b"); h = mix(h, r); R1("sext.h"); h = mix(h, r); R1("zext.h"); h = mix(h, r);
        R("rol"); h = mix(h, r); R("ror"); h = mix(h, r); RI("rori", 0); h = mix(h, r); RI("rori", 9); h = mix(h, r);
        R1("orc.b"); h = mix(h, r); R1("rev8"); h = mix(h, r); R1("brev8"); h = mix(h, r);
        R("bclr"); h = mix(h, r); R("bset"); h = mix(h, r); R("binv"); h = mix(h, r); R("bext"); h = mix(h, r);
        RI("bclri", 31); h = mix(h, r); RI("bseti", 5); h = mix(h, r); RI("binvi", 0); h = mix(h, r);
        RI("bexti", 17); h = mix(h, r);
        R("pack"); h = mix(h, r); R("packh"); h = mix(h, r); R1("zip"); h = mix(h, r); R1("unzip"); h = mix(h, r);
    }
    return h;
}

static u32 t_branch(void)
{
    u32 h = 4, i, a, b;
    for (i = 0; i < N; i++) {
        a = rnd(); b = (i & 3) ? rnd() : a;
        h = mix(h, a == b); h = mix(h, a != b); h = mix(h, (s32)a < (s32)b);
        h = mix(h, (s32)a >= (s32)b); h = mix(h, a < b); h = mix(h, a >= b);
        if ((s32)a < 0) h = mix(h, 11); else h = mix(h, 12);
        if (a == 0) h = mix(h, 13);
        if (b != 0) h = mix(h, 14);
    }
    return h;
}

static volatile uint8_t buf[256] __attribute__((aligned(4)));

static u32 t_mem(void)
{
    u32 h = 5, i, j;
    for (i = 0; i < 256; i++) buf[i] = (uint8_t)(i * 37 + 5);
    for (j = 0; j < 40; j++) {
        for (i = 0; i < 252; i++) {
            u32 v = rnd();
            volatile int8_t *sb = (volatile int8_t *)&buf[i];
            h = mix(h, buf[i]); h = mix(h, (u32)(s32)*sb);
            if (!(i & 1)) {
                h = mix(h, *(volatile uint16_t *)&buf[i]);
                h = mix(h, (u32)(s32)*(volatile int16_t *)&buf[i]);
                *(volatile uint16_t *)&buf[i] = (uint16_t)v;
            }
            if (!(i & 3)) {
                h = mix(h, *(volatile u32 *)&buf[i]);
                *(volatile u32 *)&buf[i] ^= v;
            }
            buf[i + 1] = (uint8_t)(v >> 8);
        }
    }
#if !defined(QEMU_REF) && !defined(NO_SLOWMEM)
    /* camino lento: flash (vacía) y RAM reservada */
    h = mix(h, *(volatile u32 *)0x10040000u);
    *(volatile u32 *)0x20080100u = 0x12345678u;
    h = mix(h, *(volatile u32 *)0x20080100u);
    h = mix(h, *(volatile uint16_t *)0x20080102u);
#endif
    return h;
}

/* registros que el JIT guarda en memoria: tp, s10, s11, t3-t6 */
static u32 t_memregs(void)
{
    u32 h = 6, i;
    for (i = 0; i < N; i++) {
        register u32 x4 __asm__("tp") = rnd();
        register u32 x26 __asm__("s10") = rnd();
        register u32 x27 __asm__("s11") = rnd();
        register u32 x28 __asm__("t3") = rnd();
        register u32 x29 __asm__("t4"), x30 __asm__("t5"), x31 __asm__("t6");
        __asm__ volatile(
            "add t4, tp, s10\n\t"
            "sub t5, s11, t3\n\t"
            "mul t6, t4, t5\n\t"
            "xor t4, t6, tp\n\t"
            "srai t5, t4, 3\n\t"
            "sltu t6, t5, s11\n\t"
            "addi s10, s10, -7\n\t"
            "sh2add t3, t3, s11\n\t"
            "max s11, t4, t5\n\t"
            "divu tp, t4, t3\n\t"
            : "=r"(x29), "=r"(x30), "=r"(x31), "+r"(x4), "+r"(x26), "+r"(x27), "+r"(x28));
        h = mix(h, x29); h = mix(h, x30); h = mix(h, x31); h = mix(h, x4);
        h = mix(h, x26); h = mix(h, x27); h = mix(h, x28);
        {   /* cargas y almacenes con base/valor en memoria */
            volatile u32 *p = (volatile u32 *)buf;
            register volatile u32 *t3p __asm__("t3") = p;
            register u32 t4v __asm__("t4") = x29;
            __asm__ volatile("sw t4, 8(t3)\n\tlw t5, 8(t3)\n\tlbu t6, 9(t3)" : "=r"(x30), "=r"(x31) : "r"(t3p), "r"(t4v) : "memory");
            h = mix(h, x30); h = mix(h, x31);
        }
    }
    return h;
}

/* llamadas (cm.push/cm.pop con -Os), recursión y punteros a función */
__attribute__((noinline, optimize("Os"))) static u32 fib(u32 n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
__attribute__((noinline, optimize("Os"))) static u32 many(u32 a, u32 b, u32 c, u32 d)
{
    volatile u32 x[8];
    u32 i, s = 0;
    for (i = 0; i < 8; i++) x[i] = a * i + b;
    for (i = 0; i < 8; i++) s += x[i] ^ (c >> i) ^ d;
    return s;
}
static u32 f1(u32 x) { return x * 3 + 1; }
static u32 f2(u32 x) { return x >> 1; }
static u32 t_calls(void)
{
    u32 h = 7, i, x = 27;
    u32 (*fp[2])(u32) = { f1, f2 };
    h = mix(h, fib(20));
    for (i = 0; i < 2000; i++) h = mix(h, many(rnd(), rnd(), rnd(), i));
    for (i = 0; i < 2000 && x != 1; i++) { x = fp[x & 1 ? 0 : 1](x); h = mix(h, x); }
    return h;
}

/* código automodificable: escribe "li a0, N; ret" en RAM y lo llama */
static volatile u32 code[4] __attribute__((aligned(4)));
static u32 t_smc(void)
{
    u32 h = 8, i;
    for (i = 0; i < 200; i++) {
        u32 n = i * 7 & 0x7ff, (*fn)(void);
        code[0] = 0x00000513u | (n << 20);      /* addi a0, x0, n */
        code[1] = 0x00008067u;                  /* jalr x0, 0(ra) */
        __asm__ volatile("fence.i" ::: "memory");
        fn = (u32 (*)(void))(uintptr_t)code;
        h = mix(h, fn());
        h = mix(h, fn());
    }
    return h;
}

/* bucle largo: encadenado de bloques y presupuesto */
static u32 t_loop(void)
{
    u32 h = 9, i;
    for (i = 0; i < 3000000; i++) h = h * 31 + (i ^ (h >> 3));
    return h;
}

int main(void)
{
    u32 all = 0, v;
    puts_("isatest ZX-V\n");
    v = t_alu();      line("alu     ", v); all = mix(all, v);
    v = t_mul();      line("mul     ", v); all = mix(all, v);
    v = t_bitmanip(); line("bitmanip", v); all = mix(all, v);
    v = t_branch();   line("branch  ", v); all = mix(all, v);
    v = t_mem();      line("mem     ", v); all = mix(all, v);
    v = t_memregs();  line("memregs ", v); all = mix(all, v);
    v = t_calls();    line("calls   ", v); all = mix(all, v);
    v = t_smc();      line("smc     ", v); all = mix(all, v);
    v = t_loop();     line("loop    ", v); all = mix(all, v);
    line("TOTAL   ", all);
    return 0;
}
