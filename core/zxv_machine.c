/*
 * zxv_machine.c -- la máquina ZX-V alrededor de la CPU (ver zxv_machine.h).
 */
#include "zxv_machine.h"
#include <string.h>

/* Desplazamientos en la RAM (desde 0x2000_0000) */
#define O_VIDEO     0x0400u
#define O_PAL       0x0480u
#define O_INPUT     0x0500u
#define O_SOUND     0x0600u
#define O_SYSVARS   0x0700u
#define O_AYQ       0x0800u
#define O_BEEPQ     0x0A00u
#define O_REMAP     0x1200u
#define O_PIF       0x1240u
#define O_LINETAB   0x1800u
#define O_VRAM0     0x4000u
#define VRAM_PAGE   0x18000u

#define PIF_VERSION 5u     /* como el emulador: sin actualizar ni Wi-Fi */
#define PIF_VERSION_WIFI 7u  /* con Wi-Fi (host.wifi): la ROM llama a la ranura 0x64 */
#define PIF_SLOT_BASE 0x1000u   /* en la zona de firmware */

#define E_NOENT   (-1)
#define E_ACCESS  (-9)
#define E_FAULT   (-10)
#define E_NOCARD  (-12)
#define E_NOCLOCK (-16)
#define E_INVAL   (-17)

#define CSR_MIP 0x344
#define MEIP    (1u << 11)

static inline uint8_t  *R(zxv_machine *m, uint32_t o) { return m->cpu.ram + o; }
static inline uint16_t rd16(zxv_machine *m, uint32_t o) { uint8_t *p = R(m, o); return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(zxv_machine *m, uint32_t o) { uint8_t *p = R(m, o); return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline void wr16(zxv_machine *m, uint32_t o, uint16_t v) { uint8_t *p = R(m, o); p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void wr32(zxv_machine *m, uint32_t o, uint32_t v) { uint8_t *p = R(m, o); p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* Un buffer de la CPU en la RAM, o NULL si no está entero en ella. */
static uint8_t *guest_ptr(zxv_machine *m, uint32_t addr, uint32_t len)
{
    uint32_t o = addr - RV_RAM_BASE;
    if (o >= RV_RAM_SIZE || len > RV_RAM_SIZE - o) return NULL;
    return m->cpu.ram + o;
}

uint32_t zxv_rgb565_to_rgb888(uint16_t c)
{
    unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    r = r <= 27 ? (r * 215 + 13) / 27 : 215 + (r - 27) * 10;
    b = b <= 27 ? (b * 215 + 13) / 27 : 215 + (b - 27) * 10;
    g = g <= 54 ? (g * 215 + 27) / 54 : 215 + ((g - 54) * 40 + 4) / 9;
    return r << 16 | g << 8 | b;
}

static uint16_t std_rgb565(unsigned i)
{
    unsigned lv5 = (i & 8) ? 31 : 27, lv6 = (i & 8) ? 63 : 54;
    return (uint16_t)(((i & 2) ? lv5 << 11 : 0) | ((i & 4) ? lv6 << 5 : 0) | ((i & 1) ? lv5 : 0));
}

/* ------------------------------------------------------------------ */
/* Tiempo                                                              */

static uint64_t frame_t0(const zxv_machine *m) { return m->frame * 50000u / 3u; }

uint32_t zxv_time_us(zxv_machine *m)
{
    uint64_t d = (m->cpu.instret - m->slice_instret) / (ZXV_CPU_HZ / 1000000u);
    if (d >= m->slice_us) d = m->slice_us - 1;
    return (uint32_t)(m->t_us + d);
}

/* ------------------------------------------------------------------ */
/* Interfaz con la plataforma                                          */

enum {
    PIF_IRQ_ACK = 1, PIF_TIME_US, PIF_FS_FIRST, PIF_FS_LAST = PIF_FS_FIRST + 13,
    PIF_CLOCK_GET, PIF_CLOCK_SET, PIF_LANG_GET, PIF_LANG_SET, PIF_PREFS_GET, PIF_PREFS_SET,
    PIF_UPDATE_INFO, PIF_UPDATE_START, PIF_WIFI,
};

static void pif_setup(zxv_machine *m)
{
    uint32_t i;
    for (i = 1; i < ZXV_PIF_SLOTS; i++) {
        uint32_t a = PIF_SLOT_BASE + 8 * i;
        uint32_t custom = ((ZXV_PIF_SVC + i) << 20) | 0x0Bu;    /* custom-0, imm = servicio */
        uint32_t ret = 0x00008067u;                              /* jalr x0, 0(ra) */
        memcpy(m->cpu.flash + a, &custom, 4);
        memcpy(m->cpu.flash + a + 4, &ret, 4);
    }
}

static void pif_fill(zxv_machine *m)
{
    uint32_t i;
    wr32(m, O_PIF, m->host.wifi ? PIF_VERSION_WIFI : PIF_VERSION);
    for (i = 1; i < ZXV_PIF_SLOTS; i++)
        wr32(m, O_PIF + 4 * i, RV_FLASH_BASE + PIF_SLOT_BASE + 8 * i);
}

static int valid_date(const uint8_t *c)
{
    static const uint8_t mdays[12] = { 31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    unsigned y = c[0] | c[1] << 8, mo = c[2], d = c[3];
    if (y < 2000 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > mdays[mo - 1]) return 0;
    if (mo == 2 && d == 29 && (y % 4)) return 0;
    return c[4] < 24 && c[5] < 60 && c[6] < 60;
}

static int pif_call(zxv_machine *m, unsigned n)
{
    rv_cpu *c = &m->cpu;
    uint32_t a0 = c->x[10], a1 = c->x[11];
    int32_t r = 0;
    uint8_t *p;
    (void)a1;
    switch (n) {
    case PIF_IRQ_ACK:
        c->csr[CSR_MIP] &= ~MEIP;
        break;
    case PIF_TIME_US:
        r = (int32_t)zxv_time_us(m);
        /* En la máquina real la llamada cuesta unos 2 ciclos más que aquí
           (ZXV-BENCH, 20-12-2026: 21,1 ciclos por llamada) */
        c->instret += 2;
        break;
    case PIF_CLOCK_GET:
        if (!(p = guest_ptr(m, a0, 8))) { r = E_FAULT; break; }
        if (m->host.clock_get) r = m->host.clock_get(m->host.user, p);
        else r = E_NOCLOCK;
        break;
    case PIF_CLOCK_SET:
        if (!(p = guest_ptr(m, a0, 8))) { r = E_FAULT; break; }
        if (!valid_date(p)) { r = E_INVAL; break; }
        r = m->host.clock_set ? m->host.clock_set(m->host.user, p) : E_NOCLOCK;
        break;
    case PIF_LANG_GET:
        r = (int32_t)m->lang;
        break;
    case PIF_LANG_SET: {
        unsigned l0 = a0 & 0xFF, l1 = (a0 >> 8) & 0xFF;
        if ((a0 >> 16) || l0 < 'a' || l0 > 'z' || l1 < 'a' || l1 > 'z') { r = E_INVAL; break; }
        m->lang = a0;
        if (m->host.prefs_changed) m->host.prefs_changed(m->host.user, m->prefs, m->lang);
        break;
    }
    case PIF_PREFS_GET:
        r = (int32_t)m->prefs;
        break;
    case PIF_PREFS_SET:
        m->prefs = a0;
        if (m->host.prefs_changed) m->host.prefs_changed(m->host.user, m->prefs, m->lang);
        break;
    case PIF_UPDATE_INFO: case PIF_UPDATE_START:
        /* En la Pi la ROM se cambia copiando rom.bin: con la interfaz 7 el
         * cuadro pregunta; "no está zxv-update.bin" es lo menos raro */
        r = E_NOENT;
        break;
    case PIF_WIFI: {
        /* op 0 INFO (96), 2 LIST (360), 3 JOIN (red y contraseña), 5 PAIR (1);
         * 1 SCAN, 4 OFF y 6 FORGET no usan buf */
        static const uint16_t blen[7] = { 96, 0, 360, 98, 0, 1, 0 };
        uint32_t len = a0 < 7 ? blen[a0] : 0;
        p = 0;
        if (a0 > 6) { r = E_INVAL; break; }
        if (len) {
            /* JOIN: lo que quepa hasta el final de la RAM (dos cadenas) */
            uint32_t l = len;
            while (l && !(p = guest_ptr(m, a1, l))) l--;
            if (!p || (a0 != 3 && l != len)) { r = E_FAULT; break; }
            len = l;
        }
        if (!m->host.wifi) { if (a0 == 0) { memset(p, 0, 96); r = 0; } else r = E_ACCESS; break; }
        r = m->host.wifi(m->host.user, (int)a0, p, len);
        break;
    }
    default:
        if (n >= PIF_FS_FIRST && n <= PIF_FS_LAST) { r = zxv_fs_call(m, n - PIF_FS_FIRST); break; }
        r = E_ACCESS;
        break;
    }
    c->x[10] = (uint32_t)r;
    return 0;
}

static int custom_svc(rv_cpu *c, int n)
{
    zxv_machine *m = (zxv_machine *)c->user;
    if (n > ZXV_PIF_SVC && n < ZXV_PIF_SVC + ZXV_PIF_SLOTS) return pif_call(m, (unsigned)(n - ZXV_PIF_SVC));
    if (m->host.service) return m->host.service(m->host.user, c, n);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Vídeo                                                               */

static void render(zxv_machine *m)
{
    uint8_t *ram = m->cpu.ram;
    unsigned mode = ram[O_VIDEO] & 1, page = ram[O_VIDEO + 1] & 1;
    unsigned border = ram[O_VIDEO + 2] & 15, vflags = ram[O_VIDEO + 3];
    unsigned scx = rd16(m, O_VIDEO + 4), scy = rd16(m, O_VIDEO + 6);
    unsigned remap = ram[O_VIDEO + 8] & 3, vsize = ram[O_VIDEO + 9] & 3;
    unsigned lines = mode ? 480 : 240, s = mode ? 1 : 2;
    unsigned bx = mode ? 64 : 32, by = mode ? 48 : 24, aw = mode ? 512 : 256, ah = mode ? 384 : 192;
    unsigned pw, ph, bpl;
    const uint8_t *vram = ram + O_VRAM0 + page * VRAM_PAGE;
    unsigned y;

    if (mode) { pw = 512; ph = 384; bpl = 256; }
    else switch (vsize) {
        case 1: pw = 512; ph = 384; bpl = 256; break;
        case 2: pw = 1024; ph = 192; bpl = 512; break;
        case 3: pw = 256; ph = 768; bpl = 128; break;
        default: pw = 256; ph = 192; bpl = 128; break;
    }

    for (y = 0; y < lines; y++) {
        unsigned lb = border, lt = remap, lsx = scx, lsrc = 0xFFFF;
        uint16_t bcol, col[16], line[640];
        unsigned x, i;
        if (vflags & 1) {
            const uint8_t *e = ram + O_LINETAB + y * 8;
            if (e[0] != 0xFF) lb = e[0] & 15;
            if (e[1] != 0xFF) lt = e[1] & 3;
            if ((e[2] | e[3] << 8) != 0xFFFF) lsx = e[2] | e[3] << 8;
            lsrc = e[4] | e[5] << 8;
        }
        bcol = rd16(m, O_PAL + 32 * remap + 2 * lb);
        if (y < by || y >= by + ah || (vflags & 2)) {
            for (x = 0; x < lines * 4 / 3; x++) line[x] = bcol;
        } else {
            unsigned ay = y - by, src, sx;
            const uint8_t *row;
            for (i = 0; i < 16; i++)
                col[i] = rd16(m, O_PAL + 32 * lt + 2 * (ram[O_REMAP + 16 * lt + i] & 15));
            src = (lsrc != 0xFFFF ? lsrc : ay + scy) % ph;
            row = vram + src * bpl;
            for (x = 0; x < bx; x++) line[x] = line[bx + aw + x] = bcol;
            sx = lsx % pw;
            for (x = 0; x < aw; x++) {
                unsigned px = (x + sx) & (pw - 1);       /* pw es potencia de 2 */
                uint8_t b = row[px >> 1];
                line[bx + x] = col[(px & 1) ? b >> 4 : b & 15];
            }
        }
        /* Salida 640x480: el modo 0 se dobla. */
        {
            uint16_t *o = m->fb + y * s * ZXV_OUT_W;
            if (s == 1) memcpy(o, line, sizeof(uint16_t) * 640);
            else {
                for (x = 0; x < 320; x++) o[2 * x] = o[2 * x + 1] = line[x];
                memcpy(o + ZXV_OUT_W, o, sizeof(uint16_t) * 640);
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Sonido                                                              */

static void add_event(zxv_machine *m, unsigned off, unsigned reg, uint8_t val)
{
    unsigned i;
    uint32_t key;
    if (!snd_reg_valid(reg) || m->nev >= ZXV_MAX_EVENTS) return;
    if (off >= ZXV_SAMPLES) off = ZXV_SAMPLES - 1;
    key = off << 16 | (m->nev & 0xFFFF);
    i = m->nev++;
    while (i > 0 && (m->ev_seq[i - 1] >> 16) > off) {        /* orden estable por muestra */
        m->ev[i] = m->ev[i - 1];
        m->ev_seq[i] = m->ev_seq[i - 1];
        i--;
    }
    m->ev[i] = SND_EVENT(m->sample0 + off, reg, val);
    m->ev_seq[i] = key;
    if (reg < 32) m->sh_regs[reg] = val & ays_mask(reg);
    else if (reg >= SND_REG_SMP && reg < SND_ALL) m->sh_regs[reg] = snd_persist(reg, val);
}

static void sound_slice(zxv_machine *m, unsigned k)
{
    uint8_t *ram = m->cpu.ram;
    unsigned pos = k * (ZXV_SAMPLES / ZXV_SLICES);
    static const uint16_t ctl_off[5] = { 1, 2, 3, 0x0C, 0x0D };
    static const uint8_t ctl_reg[5] = { SND_REG_STEREO, SND_REG_VOLUME, SND_REG_AFLAGS, SND_REG_SMPVOL, SND_REG_AYATT };
    unsigned i;
    uint16_t head, tail;
    uint32_t t0 = (uint32_t)frame_t0(m);

    m->beep_direct[k] = ram[O_SOUND] & 1;
    for (i = 0; i < 5; i++) {
        uint8_t v = ram[O_SOUND + ctl_off[i]];
        if (v != m->sh_ctl[i]) { m->sh_ctl[i] = v; add_event(m, pos, ctl_reg[i], v); }
    }
    /* Cola del AY */
    head = rd16(m, O_SOUND + 4); tail = rd16(m, O_SOUND + 6);
    while (tail != head) {
        const uint8_t *e = ram + O_AYQ + (tail & 255) * 2;
        add_event(m, pos, e[0], e[1]);
        tail++;
    }
    wr16(m, O_SOUND + 6, tail);
    /* Cola con marca de tiempo */
    head = rd16(m, O_SOUND + 8); tail = rd16(m, O_SOUND + 0x0A);
    while (tail != head) {
        uint32_t t = rd32(m, O_BEEPQ + (tail & 255) * 8);
        uint32_t d = rd32(m, O_BEEPQ + (tail & 255) * 8 + 4);
        int32_t dt = (int32_t)(t + 2000u - t0);
        int32_t off = dt <= 0 ? 0 : (int32_t)((int64_t)dt * 6 / 125);
        if (off >= (int32_t)ZXV_SAMPLES) break;                 /* aún no: espera */
        if (d & 0x80000000u) add_event(m, (unsigned)off, (d >> 8) & 0xFF, (uint8_t)d);
        else if (m->nbq < ZXV_MAX_EVENTS) {
            m->beep_qchg_pos[m->nbq] = (uint16_t)off;
            m->beep_qchg_val[m->nbq++] = d != 0;
        }
        tail++;
    }
    wr16(m, O_SOUND + 0x0A, tail);
    /* Subida a la memoria de sonido */
    if (ram[O_SOUND + 0xAC] == 1) {
        uint32_t src = rd32(m, O_SOUND + 0xA0), dst = rd32(m, O_SOUND + 0xA4), len = rd32(m, O_SOUND + 0xA8);
        uint8_t *p = guest_ptr(m, src, len);
        if (p && !(len & 3) && dst <= SMP_SOUND_MEM && len <= SMP_SOUND_MEM - dst) {
            memcpy(m->smpmem + dst, p, len);
            ram[O_SOUND + 0xAC] = 0;
        } else ram[O_SOUND + 0xAC] = 0x80;
    }
    /* Copias de solo lectura */
    memcpy(ram + O_SOUND + 0x10, m->sh_regs, 32);
    memcpy(ram + O_SOUND + 0x40, m->sh_regs + SND_REG_SMP, SND_SMP_REGS);
}

static void sound_frame(zxv_machine *m)
{
    snd_span_t f;
    unsigned i, qi = 0;
    for (i = 0; i < ZXV_SAMPLES; i++) {
        unsigned lv;
        while (qi < m->nbq && m->beep_qchg_pos[qi] <= i) m->beep_q = m->beep_qchg_val[qi++];
        lv = m->beep_direct[i / (ZXV_SAMPLES / ZXV_SLICES)] + m->beep_q;
        m->beeper[i] = lv == 0 ? 0 : lv == 1 ? 32768 : 0xFFFF;
    }
    memset(&f, 0, sizeof f);
    f.beeper = m->beeper;
    f.samples = ZXV_SAMPLES;
    f.ay = m->ev;
    f.events = m->nev;
    f.first = (uint32_t)m->sample0;
    sndsynth_begin(&m->snd, &f, 0);
    sndsynth_render(&m->snd, ZXV_SAMPLES, m->audio);
    m->nev = 0;
    m->nbq = 0;
    m->sample0 += ZXV_SAMPLES;
}

/* ------------------------------------------------------------------ */
/* Entrada                                                             */

/* Teclas de la matriz: semifila * 5 + bit */
#define MK(row, bit) ((row) * 5 + (bit))
#define K_CS MK(0, 0)
#define K_SS MK(7, 1)
#define K_ENTER MK(6, 0)
#define K_SPACE MK(7, 0)

static int letter_key(unsigned ch)
{
    static const char *rows[8] = { "\0zxcv", "asdfg", "qwert", "12345", "09876", "poiuy", "\0lkjh", "\0\0mnb" };
    unsigned r, b;
    if (ch >= 'A' && ch <= 'Z') ch += 32;
    for (r = 0; r < 8; r++)
        for (b = 0; b < 5; b++)
            if (rows[r][b] && (unsigned char)rows[r][b] == ch) return (int)MK(r, b);
    return -1;
}

/* Signos con SYMBOL SHIFT (spec §6.2) */
static int punct_key(uint32_t ch)
{
    static const struct { uint32_t ch; char key; } t[] = {
        { '!', '1' }, { '@', '2' }, { '#', '3' }, { '$', '4' }, { '%', '5' }, { '&', '6' },
        { '\'', '7' }, { '(', '8' }, { ')', '9' }, { '_', '0' }, { '<', 'r' }, { '>', 't' },
        { ';', 'o' }, { '"', 'p' }, { '^', 'h' }, { '-', 'j' }, { '+', 'k' }, { '=', 'l' },
        { ':', 'z' }, { 0xA3, 'x' }, { '?', 'c' }, { '/', 'v' }, { '*', 'b' }, { ',', 'n' },
        { '.', 'm' },
    };
    unsigned i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++)
        if (t[i].ch == ch) return letter_key((unsigned char)t[i].key);
    return -1;
}

static void update_matrix(zxv_machine *m)
{
    uint8_t rows[8];
    unsigned i, any_punct = 0;
    for (i = 0; i < 256; i++) any_punct |= m->punct_hid[i] != 0;
    memset(rows, 0xFF, 8);
    for (i = 0; i < 40; i++)
        if (m->matrix_keys[i]) rows[i / 5] &= (uint8_t)~(1u << (i % 5));
    if ((m->mods & 0x22) && !any_punct) rows[0] &= (uint8_t)~1u;      /* Shift -> CAPS SHIFT */
    if (m->mods & 0x11) rows[7] &= (uint8_t)~2u;                     /* Ctrl -> SYMBOL SHIFT */
    memcpy(m->cpu.ram + O_INPUT, rows, 8);
}

static void hid_matrix(unsigned hid, int *k1, int *k2)
{
    *k1 = *k2 = -1;
    if (hid >= 0x04 && hid <= 0x1D) *k1 = letter_key('a' + hid - 0x04);
    else if (hid >= 0x1E && hid <= 0x26) *k1 = letter_key('1' + hid - 0x1E);
    else if (hid == 0x27) *k1 = letter_key('0');
    else if (hid == 0x28 || hid == 0x58) *k1 = K_ENTER;
    else if (hid == 0x2C) *k1 = K_SPACE;
    else if (hid == 0x2A) { *k1 = K_CS; *k2 = letter_key('0'); }       /* DELETE */
    else if (hid == 0x29) { *k1 = K_CS; *k2 = K_SPACE; }               /* BREAK */
    else if (hid == 0x50) { *k1 = K_CS; *k2 = letter_key('5'); }
    else if (hid == 0x51) { *k1 = K_CS; *k2 = letter_key('6'); }
    else if (hid == 0x52) { *k1 = K_CS; *k2 = letter_key('7'); }
    else if (hid == 0x4F) { *k1 = K_CS; *k2 = letter_key('8'); }
}

static void fifo_push(zxv_machine *m, uint16_t code)
{
    uint8_t *ram = m->cpu.ram;
    uint8_t head = ram[O_INPUT + 8], tail = ram[O_INPUT + 9];
    if ((uint8_t)(head - tail) >= 64) return;
    wr16(m, O_INPUT + 0x80 + (head & 63) * 2, code);
    ram[O_INPUT + 8] = (uint8_t)(head + 1);
}

void zxv_keyboard(zxv_machine *m, int present)
{
    m->no_kbd = !present;
    m->cpu.ram[O_INPUT + 0x31] = m->no_kbd;              /* KBD_INFO */
}

void zxv_mods(zxv_machine *m, uint8_t mods)
{
    m->mods = mods;
    m->hid_down[0xE0 >> 3] = mods;               /* KEYMAP: 0xE0-0xE7 */
    m->cpu.ram[O_INPUT + 0x10 + (0xE0 >> 3)] = mods;
    m->cpu.ram[O_INPUT + 0x30] = mods;
    update_matrix(m);
}

void zxv_key(zxv_machine *m, unsigned hid, int down, uint32_t ch)
{
    uint8_t *ram = m->cpu.ram;
    int k1, k2;
    if (hid >= 256 || hid >= 0xE0) return;
    if (!!(m->hid_down[hid >> 3] & (1u << (hid & 7))) == !!down)
        return;                                  /* repetición del anfitrión, o ya suelta */
    /* Ctrl+Alt+Supr: reinicio de emergencia */
    if (down && hid == 0x4C && (m->mods & 0x11) && (m->mods & 0x44)) {
        uint32_t pc = m->boot_pc;
        zxv_power_on(m);
        zxv_start(m, pc);
        return;
    }
    if (down) {
        ram[O_INPUT + 0x50 + (hid >> 3)] ^= (uint8_t)(1u << (hid & 7));       /* KEY_HITS antes */
        m->hid_down[hid >> 3] |= (uint8_t)(1u << (hid & 7));
    } else m->hid_down[hid >> 3] &= (uint8_t)~(1u << (hid & 7));
    memcpy(ram + O_INPUT + 0x10, m->hid_down, 32);

    /* Matriz */
    if (down) {
        int pk = ch ? punct_key(ch) : -1;
        if (pk >= 0) { m->punct_hid[hid] = (uint8_t)(pk + 1); m->matrix_keys[K_SS]++; m->matrix_keys[pk]++; }
        else {
            hid_matrix(hid, &k1, &k2);
            if (k1 >= 0) m->matrix_keys[k1]++;
            if (k2 >= 0) m->matrix_keys[k2]++;
        }
    } else {
        if (m->punct_hid[hid]) {
            int pk = m->punct_hid[hid] - 1;
            m->punct_hid[hid] = 0;
            if (m->matrix_keys[K_SS]) m->matrix_keys[K_SS]--;
            if (m->matrix_keys[pk]) m->matrix_keys[pk]--;
        } else {
            hid_matrix(hid, &k1, &k2);
            if (k1 >= 0 && m->matrix_keys[k1]) m->matrix_keys[k1]--;
            if (k2 >= 0 && m->matrix_keys[k2]) m->matrix_keys[k2]--;
        }
    }
    update_matrix(m);

    /* Cola de teclas */
    if (down) {
        uint16_t code;
        if (hid == 0x28 || hid == 0x58) code = 0x0D;
        else if (hid == 0x2A) code = 0x08;
        else if (hid == 0x2B) code = 0x09;
        else if (hid == 0x29) { code = 0x1B; wr32(m, O_SYSVARS + 0x1C, rd32(m, O_SYSVARS + 0x1C) | 2); }
        else if (ch >= 0x20 && ch < 0x10000 && !(m->mods & 0x11)) code = (uint16_t)ch;
        else code = (uint16_t)(0xF000u | hid);
        fifo_push(m, code);
        m->rep_code = code; m->rep_hid = hid; m->rep_frames = 0;
    } else if (hid == m->rep_hid) m->rep_hid = 0;
}

void zxv_joy(zxv_machine *m, int n, uint16_t bits)
{
    uint16_t old;
    if (n < 0 || n > 3) return;
    old = rd16(m, O_INPUT + 0x40 + 2 * n);
    wr16(m, O_INPUT + 0x70 + 2 * n, (uint16_t)(rd16(m, O_INPUT + 0x70 + 2 * n) ^ (bits & ~old & 0x7FFF)));
    wr16(m, O_INPUT + 0x40 + 2 * n, bits);
}

void zxv_mouse(zxv_machine *m, int dx, int dy, int wheel, uint8_t buttons)
{
    wr16(m, O_INPUT + 0x48, (uint16_t)(rd16(m, O_INPUT + 0x48) + dx));
    wr16(m, O_INPUT + 0x4A, (uint16_t)(rd16(m, O_INPUT + 0x4A) + dy));
    m->cpu.ram[O_INPUT + 0x4C] = buttons & 7;
    m->cpu.ram[O_INPUT + 0x4D] = (uint8_t)(m->cpu.ram[O_INPUT + 0x4D] + wheel);
}

static void key_repeat(zxv_machine *m)
{
    if (!m->rep_hid) return;
    m->rep_frames++;
    if (m->rep_frames >= 30 && (m->rep_frames - 30) % 3 == 0) fifo_push(m, m->rep_code);
}

/* ------------------------------------------------------------------ */

int zxv_init(zxv_machine *m, const zxv_host *h)
{
    memset(m, 0, sizeof *m);
    if (h) m->host = *h;
    if (!m->host.run) m->host.run = rv_run;
    if (!m->host.inval) m->host.inval = rv_invalidate_range;
    m->fs.sd = m->host.sd;
    if (rv_init(&m->cpu)) return -1;
    m->cpu.custom = custom_svc;
    m->cpu.user = m;
    m->lang = 0x7365;                    /* "es" */
    sndsynth_memory(&m->snd, m->smpmem);
    pif_setup(m);
    return 0;
}

void zxv_power_on(zxv_machine *m)
{
    uint8_t *ram = m->cpu.ram;
    unsigned t, i;
    memset(ram, 0, RV_RAM_SIZE);
    memset(m->cpu.x, 0, sizeof m->cpu.x);
    memset(m->smpmem, 0, sizeof m->smpmem);
    memset(m->sh_regs, 0, sizeof m->sh_regs);
    memset(m->sh_ctl, 0, sizeof m->sh_ctl);
    memset(m->hid_down, 0, sizeof m->hid_down);
    memset(m->matrix_keys, 0, sizeof m->matrix_keys);
    memset(m->punct_hid, 0, sizeof m->punct_hid);
    m->nev = m->nbq = 0;
    m->beep_q = 0;
    m->rep_hid = 0;
    m->halted = m->faulted = 0;
    sndsynth_reset(&m->snd);
    zxv_fs_reset(m);
    /* Lo que deja la plataforma: paletas y remapeos de serie, salida, teclado. */
    for (t = 0; t < 4; t++)
        for (i = 0; i < 16; i++) {
            wr16(m, O_PAL + 32 * t + 2 * i, std_rgb565(i));
            ram[O_REMAP + 16 * t + i] = (uint8_t)i;
        }
    wr32(m, O_VIDEO + 0x0C, 2u | 60u << 8 | 2u << 16);
    memset(ram + O_INPUT, 0xFF, 8);
    ram[O_INPUT + 0x31] = m->no_kbd;
    update_matrix(m);
    pif_fill(m);
    if (m->host.flush) m->host.flush(&m->cpu);
    rv_flush_code(&m->cpu);
}

int zxv_load_flash(zxv_machine *m, uint32_t addr, const void *p, uint32_t n)
{
    uint32_t o = addr - RV_FLASH_BASE;
    if (o >= RV_FLASH_SIZE || n > RV_FLASH_SIZE - o) return -1;
    memcpy(m->cpu.flash + o, p, n);
    return 0;
}

int zxv_load_ram(zxv_machine *m, uint32_t addr, const void *p, uint32_t n)
{
    uint8_t *d = guest_ptr(m, addr, n);
    if (!d) return -1;
    memcpy(d, p, n);
    return 0;
}

void zxv_start(zxv_machine *m, uint32_t pc)
{
    if (m->host.flush) m->host.flush(&m->cpu);
    rv_flush_code(&m->cpu);
    memset(m->cpu.csr, 0, sizeof m->cpu.csr);
    m->boot_pc = pc;
    rv_set_pc(&m->cpu, pc);
}

void zxv_frame(zxv_machine *m)
{
    const int32_t per_slice = (int32_t)(ZXV_CPU_HZ / 60 / ZXV_SLICES);
    uint64_t t0 = frame_t0(m), t1 = (m->frame + 1) * 50000u / 3u;
    unsigned k;

    for (k = 0; k < ZXV_SLICES; k++) {
        m->t_us = t0 + (t1 - t0) * k / ZXV_SLICES;
        m->slice_us = (uint32_t)(t0 + (t1 - t0) * (k + 1) / ZXV_SLICES - m->t_us);
        m->slice_instret = m->cpu.instret;
        /* time_us sin llamar al servicio (lo usa el JIT; ver zxv_time_us) */
        m->cpu.tus_svc = ZXV_PIF_SVC + PIF_TIME_US;
        m->cpu.tus_div = ZXV_CPU_HZ / 1000000u;
        m->cpu.tus_max = m->slice_us - 1;
        m->cpu.tus_t = (uint32_t)m->t_us;
        m->cpu.tus_extra = 2;
        m->cpu.tus_base = m->slice_instret;
        if (m->halted && (m->cpu.csr[CSR_MIP] & m->cpu.csr[0x304])) m->halted = 0;
        while (!m->halted && !m->faulted) {
            int64_t used = (int64_t)(m->cpu.instret - m->slice_instret);
            int r;
            /* En ciclos del Hazard3; el último bloque puede pasarse un poco */
            if (per_slice - used <= 0) break;
            r = m->host.run(&m->cpu, (int32_t)(per_slice - used));
            if (r == RV_WFI) m->halted = 1;
            else if (r == RV_FAULT) {
                m->faulted = 1;
                if (m->host.fault) m->host.fault(m->host.user, m->cpu.cause, m->cpu.tval, rv_get_pc(&m->cpu));
            }
        }
        sound_slice(m, k);
    }
    /* VBLANK */
    render(m);
    wr32(m, O_VIDEO + 0x0C, 2u | 60u << 8 | 2u << 16);
    m->cpu.csr[CSR_MIP] |= MEIP;
    key_repeat(m);
    sound_frame(m);
    m->frame++;
}
