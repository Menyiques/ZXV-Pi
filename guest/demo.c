/*
 * demo.c -- prueba de la máquina sin la ROM oficial: hace de su propia
 * "mini-ROM" (mtvec, VBLANK con irq_ack por la interfaz de la plataforma) y
 * prueba el vídeo, el sonido y el teclado tocando los registros (spec §4-§6).
 *
 *   - Página 0: barras de los 16 colores y un patrón, con scroll horizontal.
 *   - Tabla por línea: borde en franjas que se mueven, y una zona con otra
 *     paleta (tabla 1) que va cambiando.
 *   - La matriz del Spectrum (8x5 cuadros) se pinta según KEYROWS.
 *   - Cada tecla de la cola deja un cuadro con su código y hace un clic en la
 *     cola del beeper; el AY toca un arpegio.
 *   - Los cuatro mandos (JOY0-JOY3), un cuadro por bit.
 *   - M cambia de modo (0/1).
 */
#include <stdint.h>

#define SYS       0x20000000u
#define REG8(o)   (*(volatile uint8_t *)(SYS + (o)))
#define REG16(o)  (*(volatile uint16_t *)(SYS + (o)))
#define REG32(o)  (*(volatile uint32_t *)(SYS + (o)))

#define MODE      REG8(0x400)
#define PAGE      REG8(0x401)
#define BORDER    REG8(0x402)
#define VFLAGS    REG8(0x403)
#define SCROLL_X  REG16(0x404)
#define SCROLL_Y  REG16(0x406)
#define REMAPREG  REG8(0x408)
#define PAL(t, i) REG16(0x480 + 32 * (t) + 2 * (i))
#define KEYROW(r) REG8(0x500 + (r))
#define KEY_HEAD  REG8(0x508)
#define KEY_TAIL  REG8(0x509)
#define KEY_FIFO(i) REG16(0x580 + 2 * (i))
#define JOY(n)    REG16(0x540 + 2 * (n))
#define AY_STEREO REG8(0x601)
#define VOLUME    REG8(0x602)
#define AY_HEAD   REG16(0x604)
#define AY_TAIL   REG16(0x606)
#define BEEP_HEAD REG16(0x608)
#define BEEP_TAIL REG16(0x60A)
#define LINE(y)   ((volatile uint8_t *)(SYS + 0x1800 + 8 * (y)))
#define PIF(n)    (*(uint32_t (**)(uint32_t))(SYS + 0x1240 + 4 * (n)))

static volatile uint32_t frames;
static uint8_t mode;

void irq_entry(void);
__asm__(
    ".section .text\n"
    ".align 2\n"
    "irq_entry:\n"
    "  addi sp, sp, -64\n"
    "  sw ra, 0(sp)\n  sw t0, 4(sp)\n  sw t1, 8(sp)\n  sw t2, 12(sp)\n"
    "  sw a0, 16(sp)\n sw a1, 20(sp)\n sw a2, 24(sp)\n sw a3, 28(sp)\n"
    "  sw a4, 32(sp)\n sw a5, 36(sp)\n sw a6, 40(sp)\n sw a7, 44(sp)\n"
    "  sw t3, 48(sp)\n sw t4, 52(sp)\n sw t5, 56(sp)\n sw t6, 60(sp)\n"
    "  call irq_c\n"
    "  lw ra, 0(sp)\n  lw t0, 4(sp)\n  lw t1, 8(sp)\n  lw t2, 12(sp)\n"
    "  lw a0, 16(sp)\n lw a1, 20(sp)\n lw a2, 24(sp)\n lw a3, 28(sp)\n"
    "  lw a4, 32(sp)\n lw a5, 36(sp)\n lw a6, 40(sp)\n lw a7, 44(sp)\n"
    "  lw t3, 48(sp)\n lw t4, 52(sp)\n lw t5, 56(sp)\n lw t6, 60(sp)\n"
    "  addi sp, sp, 64\n"
    "  mret\n");

void irq_c(void)
{
    uint32_t cause;
    __asm__ volatile("csrr %0, mcause" : "=r"(cause));
    if ((int32_t)cause < 0) {          /* interrupción: el VBLANK */
        PIF(1)(0);                     /* irq_ack */
        frames++;
    } else {
        BORDER = 2;                    /* excepción: borde rojo y parada */
        for (;;) {}
    }
}

static void ay(unsigned reg, unsigned val)
{
    while ((uint16_t)(AY_HEAD - AY_TAIL) >= 256) {}
    uint16_t h = AY_HEAD;
    REG8(0x800 + (h & 255) * 2) = (uint8_t)reg;
    REG8(0x801 + (h & 255) * 2) = (uint8_t)val;
    __asm__ volatile("fence w, w");
    AY_HEAD = (uint16_t)(h + 1);
}

static void beep_at(uint32_t t, uint32_t level)
{
    uint16_t h = BEEP_HEAD;
    if ((uint16_t)(h - BEEP_TAIL) >= 256) return;
    REG32(0xA00 + (h & 255) * 8) = t;
    REG32(0xA04 + (h & 255) * 8) = level;
    __asm__ volatile("fence w, w");
    BEEP_HEAD = (uint16_t)(h + 1);
}

static inline uint8_t *vram(unsigned page) { return (uint8_t *)(SYS + 0x4000 + page * 0x18000); }

static void plot(unsigned x, unsigned y, unsigned c)
{
    unsigned bpl = mode ? 256 : 128;
    uint8_t *p = vram(0) + y * bpl + (x >> 1);
    *p = (x & 1) ? (uint8_t)((*p & 0x0F) | c << 4) : (uint8_t)((*p & 0xF0) | c);
}

static void rect(unsigned x, unsigned y, unsigned w, unsigned h, unsigned c)
{
    for (unsigned j = 0; j < h; j++)
        for (unsigned i = 0; i < w; i++) plot(x + i, y + j, c);
}

static unsigned W(void) { return mode ? 512 : 256; }
static unsigned H(void) { return mode ? 384 : 192; }

static void draw_static(void)
{
    unsigned w = W(), h = H(), bw = w / 16;
    rect(0, 0, w, h, 0);
    for (unsigned c = 0; c < 16; c++) rect(c * bw, 0, bw, h / 4, c);
    for (unsigned y = h / 4; y < h / 2; y++)
        for (unsigned x = 0; x < w; x++) plot(x, y, ((x >> 3) ^ (y >> 3)) & 1 ? 7 : 1);
    /* zona de la tabla 1: un degradado de los 16 índices */
    for (unsigned y = h / 2; y < h * 5 / 8; y++)
        for (unsigned x = 0; x < w; x++) plot(x, y, (x * 16 / w) & 15);
}

static void set_mode(unsigned m)
{
    mode = (uint8_t)m;
    MODE = (uint8_t)m;
    draw_static();
}

static const uint16_t notes[8] = { 0x1AB, 0x153, 0x11D, 0xD5, 0x11D, 0x153, 0x1AB, 0x23B };

int main(void)
{
    uint32_t last = 0, keys = 0;
    uint32_t mtvec = (uint32_t)irq_entry;
    __asm__ volatile("csrw mtvec, %0" ::"r"(mtvec));
    __asm__ volatile("csrs mie, %0" ::"r"(1u << 11));
    __asm__ volatile("csrsi mstatus, 8");

    VOLUME = 200; AY_STEREO = 1;
    ay(7, 0x3E);                       /* solo tono A */
    ay(8, 12);
    set_mode(0);
    BORDER = 1;
    VFLAGS = 1;                        /* tabla por línea */

    for (;;) {
        __asm__ volatile("wfi");
        if (frames == last) continue;
        last = frames;
        unsigned w = W(), h = H(), lines = mode ? 480 : 240, by = mode ? 48 : 24;

        /* Tabla por línea: franjas de borde, scroll ondulado en el patrón y
           la tabla 1 en la zona del degradado. */
        for (unsigned y = 0; y < lines; y++) {
            volatile uint8_t *e = LINE(y);
            e[0] = (uint8_t)(((y + last) >> 3) & 7);
            e[1] = 0xFF;
            e[2] = e[3] = 0xFF;
            e[4] = e[5] = 0xFF;
            e[6] = e[7] = 0;
            if (y >= by + h / 4 && y < by + h / 2) {
                unsigned tri = (y + last) & 31, sx = (last + (tri < 16 ? tri : 31 - tri)) & (w - 1);
                e[2] = (uint8_t)sx; e[3] = (uint8_t)(sx >> 8);
            }
            if (y >= by + h / 2 && y < by + h * 5 / 8) e[1] = 1;
        }
        /* La paleta 1 gira */
        for (unsigned i = 0; i < 16; i++) {
            unsigned v = (i + last / 4) & 15;
            PAL(1, i) = (uint16_t)((v * 2) << 11 | (63 - v * 4) << 5 | (v * 2));
        }
        /* La matriz del Spectrum */
        for (unsigned r = 0; r < 8; r++)
            for (unsigned b = 0; b < 5; b++) {
                unsigned on = !(KEYROW(r) & (1u << b));
                rect(8 + b * 10, h * 5 / 8 + 4 + r * 8, 8, 6, on ? 14 : 1);
            }
        /* Los mandos: una fila por JOYn, un cuadro por bit (el 15, conectado) */
        for (unsigned n = 0; n < 4; n++) {
            uint16_t j = JOY(n);
            for (unsigned bit = 0; bit < 16; bit++)
                rect(64 + bit * 12, h * 5 / 8 + 46 + n * 6, 10, 4,
                     (j >> bit) & 1 ? (bit == 15 ? 14 : 12) : 1);
        }
        /* La cola de teclas */
        while (KEY_TAIL != KEY_HEAD) {
            uint16_t k = KEY_FIFO(KEY_TAIL & 63);
            KEY_TAIL = (uint8_t)(KEY_TAIL + 1);
            if (k == 'm' || k == 'M') { set_mode(mode ^ 1); w = W(); h = H(); continue; }
            unsigned x = 64 + (keys % 16) * 12, y = h * 5 / 8 + 4 + ((keys / 16) % 4) * 10;
            for (unsigned bit = 0; bit < 16; bit++)
                rect(x + (bit & 3) * 2, y + (bit >> 2) * 2, 2, 2, (k >> bit) & 1 ? 12 : 1);
            keys++;
            /* clic: 4 ciclos a 2 kHz por la cola con marca de tiempo */
            uint32_t t = PIF(2)(0);
            for (unsigned i = 0; i < 8; i++) beep_at(t + i * 250, ~i & 1);
        }
        /* Arpegio */
        if (last % 10 == 0) {
            uint16_t n = notes[(last / 10) & 7];
            ay(0, n & 0xFF); ay(1, n >> 8);
        }
    }
}
