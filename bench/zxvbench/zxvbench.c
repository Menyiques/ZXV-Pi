/*
 * zxvbench.c - Prueba de rendimiento para ZX-V (programa nativo .zxv).
 *
 * Hace el mismo trabajo en cualquier ZX-V (la máquina de las dos Pico 2, el
 * emulador de Windows o ZXV-Pi) y saca, por prueba:
 *   - us:     el tiempo con time_us (el de la máquina; en un emulador, el suyo)
 *   - ciclos: mcycle; instr: minstret (lo que cuente cada una)
 *   - suma:   una comprobación del resultado, que debe salir igual en todas
 * Al final, el tiempo total por time_us y por el reloj (clock_get, el de la
 * pared si está en hora), para ver si el emulador va de verdad a su ritmo.
 * Guarda lo mismo en el fichero zxvbench.txt de la unidad actual.
 *
 * Las pruebas se hacen con las interrupciones desactivadas (spec §9.1.3):
 * solo cuenta la CPU.
 */
#include <stdint.h>
#include "zxv.h"
#include "zxv_api.h"

#define VERSION "1.0"

/* ---------------------------------------------------------------- */
static inline uint32_t rd_mcycle(void)   { uint32_t v; __asm__ volatile("csrr %0, mcycle" : "=r"(v)); return v; }
static inline uint32_t rd_minstret(void) { uint32_t v; __asm__ volatile("csrr %0, minstret" : "=r"(v)); return v; }
static inline void irq_off(void) { __asm__ volatile("csrci mstatus, 8" ::: "memory"); }
static inline void irq_on(void)  { __asm__ volatile("csrsi mstatus, 8" ::: "memory"); }

/* ---------------------------------------------------------------- */
/* Texto (sin libc)                                                   */
static char out[2048];
static unsigned outn;

static void put(const char *s) { while (*s && outn < sizeof out - 1) out[outn++] = *s++; out[outn] = 0; }

static char *utoa_(uint32_t v, char *e)          /* escribe hacia atrás desde e */
{
    *--e = 0;
    do { *--e = (char)('0' + v % 10u); v /= 10u; } while (v);
    return e;
}

static void putu(uint32_t v, int width)          /* alineado a la derecha */
{
    char b[12], *s = utoa_(v, b + sizeof b);
    int n = (int)(b + sizeof b - 1 - s);
    while (n++ < width) put(" ");
    put(s);
}

static void puthex(uint32_t v)
{
    char b[9];
    for (int i = 7; i >= 0; i--) { b[i] = "0123456789ABCDEF"[v & 15]; v >>= 4; }
    b[8] = 0;
    put(b);
}

static void putfix(uint32_t v, int dec, int width)   /* v / 10^dec */
{
    uint32_t p = 1;
    for (int i = 0; i < dec; i++) p *= 10u;
    char b[16], *s = utoa_(v / p, b + 8);
    int n = (int)(b + 8 - 1 - s) + 1 + dec;
    while (n++ < width) put(" ");
    put(s);
    put(",");
    uint32_t f = v % p;
    for (int i = dec - 1; i >= 0; i--) { b[i] = (char)('0' + f % 10u); f /= 10u; }
    b[dec] = 0;
    put(b);
}

static unsigned shown;                           /* lo que ya está en la pantalla */
static void flush_screen(void)
{
    zxv_print_str(out + shown);
    shown = outn;
}

/* ---------------------------------------------------------------- */
/* Las pruebas                                                        */
#define BUF_WORDS (64u * 1024u / 4u)
static uint32_t buf[BUF_WORDS];                  /* 64 KB en la RAM de usuario */
static uint8_t sieve[32768];

static uint32_t __attribute__((noinline)) t_alu(void)
{
    uint32_t x = 0x12345678u, s = 0;
    for (uint32_t i = 0; i < 4000000u; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;  /* xorshift32 */
        s += x + (i & 7);
    }
    return s ^ x;
}

static uint32_t __attribute__((noinline)) t_muldiv(void)
{
    uint32_t s = 1, d = 7;
    for (uint32_t i = 1; i <= 1000000u; i++) {
        s = s * 2654435761u + i;
        d += s / (i | 1u);
        d ^= (uint32_t)(((uint64_t)s * d) >> 32);
        d += s % 97u;
    }
    return s ^ d;
}

static uint32_t __attribute__((noinline)) t_mem(void)
{
    uint32_t s = 0;
    for (uint32_t r = 0; r < 40; r++) {
        for (uint32_t i = 0; i < BUF_WORDS; i++) buf[i] = i * 3u + r;
        for (uint32_t i = 0; i < BUF_WORDS; i += 1) s += buf[(i * 17u) & (BUF_WORDS - 1u)];
        uint8_t *b = (uint8_t *)buf;
        for (uint32_t i = 0; i < 4096; i++) s ^= (uint32_t)b[i * 13u] << (i & 7);
    }
    return s;
}

static uint32_t __attribute__((noinline)) t_branch(void)
{
    uint32_t count = 0;
    for (uint32_t r = 0; r < 30; r++) {
        for (uint32_t i = 0; i < sizeof sieve; i++) sieve[i] = 1;
        count = 0;
        for (uint32_t i = 2; i < sizeof sieve; i++)
            if (sieve[i]) { count++; for (uint32_t k = i + i; k < sizeof sieve; k += i) sieve[k] = 0; }
    }
    /* CRC-32 bit a bit: un salto por bit */
    uint32_t crc = 0xFFFFFFFFu;
    const uint8_t *p = sieve;
    for (uint32_t i = 0; i < 16384; i++) {
        crc ^= p[i] + i;
        for (int k = 0; k < 8; k++) crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
    return count ^ crc;
}

static uint32_t __attribute__((noinline)) fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static uint32_t __attribute__((noinline)) t_call(void) { return fib(27); }

static uint32_t __attribute__((noinline)) t_vram(void)
{
    /* 24 KB de la página 1, que no se ve (se ve la 0): rellenos de 32 bits y de bytes. */
    volatile uint32_t *v = (volatile uint32_t *)ZXV_VRAM1_BASE;
    volatile uint8_t *vb = (volatile uint8_t *)ZXV_VRAM1_BASE;
    uint32_t s = 0;
    for (uint32_t r = 0; r < 60; r++) {
        uint32_t pat = 0x11111111u * (r & 15u);
        for (uint32_t i = 0; i < 6144u; i++) v[i] = pat ^ i;
        for (uint32_t i = 0; i < 6144u; i += 3) s += v[i];
        for (uint32_t i = 0; i < 24576u; i += 7) vb[i] = (uint8_t)(i + r);
    }
    return s;
}

static uint32_t __attribute__((noinline)) t_api(void)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < 20000u; i++) s += zxv_time_us() & 1u;
    __asm__ volatile("" :: "r"(s));
    return 0;                                    /* lo leído cambia: no entra en la suma */
}

typedef struct { const char *name; uint32_t (*fn)(void); uint32_t reps; } test_t;
static const test_t tests[] = {
    { "ALU    ", t_alu, 4 },
    { "MUL/DIV", t_muldiv, 5 },
    { "MEMORIA", t_mem, 20 },
    { "SALTOS ", t_branch, 8 },
    { "LLAMADA", t_call, 20 },
    { "VRAM   ", t_vram, 40 },
    { "API    ", t_api, 200 },
};
#define NTESTS (sizeof tests / sizeof tests[0])

static int clock_secs(uint32_t *s)
{
    zxv_clock c;
    if (zxv_clock_get(&c) != 0) return 0;
    *s = ((uint32_t)c.day * 24u + c.hour) * 3600u + c.min * 60u + c.sec;
    return 1;
}

/* Espera a que cambie el segundo del reloj (máx. ~1,5 s) para medir desde el borde. */
static uint32_t edge_us;
static int clock_edge(uint32_t *s)
{
    uint32_t a, b, t0 = zxv_time_us();
    if (!clock_secs(&a)) return 0;
    do { if (!clock_secs(&b)) return 0; } while (b == a && zxv_time_us() - t0 < 1500000u);
    *s = b;
    edge_us = zxv_time_us();
    return b != a;
}

int main(void)
{
    zxv_set_mode(1);                             /* 512 x 384: 64 columnas */
    zxv_text_colors(0, 7);
    zxv_cls(7);
    zxv_text_at(0, 0);

    uint32_t hz = *(volatile uint32_t *)ZXV_SV_CPU_HZ;
    put("ZXV-BENCH " VERSION "   CPU "); putu(hz / 1000000u, 0); put(" MHz   API ");
    uint32_t av = zxv_api_version(); putu(av >> 16, 0); put("."); putu(av & 0xFFFFu, 0); put("\n\n");
    put("Prueba        us        ciclos       instr   CPI  MHz  suma\n");
    flush_screen();

    uint32_t cs0 = 0, cs1 = 0;
    int have_clock = clock_edge(&cs0);
    uint32_t span0 = edge_us;
    uint32_t tot_us = 0, tot_cyc = 0, all = 0;

    for (unsigned t = 0; t < NTESTS; t++) {
        irq_off();
        uint32_t u0 = zxv_time_us(), c0 = rd_mcycle(), i0 = rd_minstret();
        uint32_t r = 0;
        for (uint32_t k = 0; k < tests[t].reps; k++) r = r * 31u + tests[t].fn();
        uint32_t i1 = rd_minstret(), c1 = rd_mcycle(), u1 = zxv_time_us();
        irq_on();
        uint32_t us = u1 - u0, cyc = c1 - c0, ins = i1 - i0;
        tot_us += us; tot_cyc += cyc; all = all * 31u + r;
        put(tests[t].name); putu(us, 10); putu(cyc, 14); putu(ins, 12);
        putfix(ins ? (uint32_t)((uint64_t)cyc * 100u / ins) : 0, 2, 6);
        putu(us ? (cyc + us / 2u) / us : 0, 5);
        put("  "); puthex(r); put("\n");
        flush_screen();
    }

    int clock_ok = have_clock && clock_edge(&cs1);
    put("\nTOTAL  "); putu(tot_us, 10); putu(tot_cyc, 14); put("   suma "); puthex(all); put("\n");
    put("time_us: "); putfix(tot_us / 1000u, 3, 0); put(" s");
    if (clock_ok) {
        /* De un cambio de segundo del reloj al otro: lo que dice time_us y
         * lo que dice el reloj. En la maquina real coinciden. */
        uint32_t secs = cs1 - cs0, span = edge_us - span0;
        put("\nDe borde a borde: time_us "); putfix(span / 1000u, 3, 0);
        put(" s, reloj "); putu(secs, 0); put(" s");
    } else put("   reloj: no esta en hora");
    put("\n");
    put("Referencia: la maquina real a 144 MHz da 144 en MHz.\n");
    flush_screen();

    int f = zxv_file_open("zxvbench.txt", ZXV_O_WRITE | ZXV_O_CREATE | ZXV_O_TRUNC);
    zxv_print_str("\n");
    if (f >= 0) {
        zxv_file_write(f, out, outn);
        zxv_file_close(f);
        zxv_print_str("Guardado en zxvbench.txt.");
    } else zxv_print_str("No se pudo guardar zxvbench.txt.");
    zxv_print_str(" Pulsa una tecla.");

    while (zxv_key_get() <= 0) zxv_wait_vblank();
    return 0;
}
