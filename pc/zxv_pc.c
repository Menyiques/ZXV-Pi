/*
 * zxv_pc.c -- arnés de PC de la máquina (Win32, sin dependencias): ventana
 * con la imagen, sonido por waveOut y teclado.
 *
 *   zxv_pc programa.bin                    ventana (carga en 0x2003_4000)
 *   zxv_pc --headless N prog.bin img.bmp sonido.wav [--type TEXTO]
 *                                          N imágenes sin ventana; guarda la
 *                                          última imagen y todo el sonido
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <mmsystem.h>
#include <xinput.h>
#include "../core/zxv_machine.h"
#include "fs_win.h"
#include "../core/zxv_joy.h"
#ifdef RV_STATS
extern uint64_t rvs_insn, rvs_xfer_flash, rvs_xfer_ram;
#endif

void *rv_host_alloc(size_t n) { return calloc(1, n); }
void  rv_host_free(void *p) { free(p); }

static zxv_machine *M;
static uint32_t pix[ZXV_OUT_W * ZXV_OUT_H];
static uint32_t *lut;

static void fault(void *u, uint32_t cause, uint32_t tval, uint32_t pc)
{
    (void)u;
    fprintf(stderr, "FALLO de la CPU: causa %u, tval 0x%08x, pc 0x%08x\n", cause, tval, pc);
}

static int clock_get(void *u, uint8_t c[8])
{
    SYSTEMTIME st;
    (void)u;
    GetLocalTime(&st);
    c[0] = (uint8_t)st.wYear; c[1] = (uint8_t)(st.wYear >> 8);
    c[2] = (uint8_t)st.wMonth; c[3] = (uint8_t)st.wDay;
    c[4] = (uint8_t)st.wHour; c[5] = (uint8_t)st.wMinute; c[6] = (uint8_t)st.wSecond;
    c[7] = (uint8_t)(st.wDayOfWeek ? st.wDayOfWeek : 7);
    return 0;
}

/* Servicios de los programas de prueba: 0 salir, 1 escribir un carácter. */
static int exited = -1;
static int service(void *u, rv_cpu *c, int n)
{
    (void)u;
    if (n == 0) { exited = (int)c->x[10]; return 1; }
    if (n == 1) { putchar((int)(c->x[10] & 0xFF)); return 0; }
    return 1;
}

static void convert(void)
{
    int i;
    for (i = 0; i < ZXV_OUT_W * ZXV_OUT_H; i++) pix[i] = lut[M->fb[i]];
}

/* --- Teclado: código de exploración (set 1) a uso HID ------------------- */

static unsigned sc_to_hid(unsigned sc, int ext)
{
    static const uint8_t t[0x59] = {
        0, 0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A, 0x2B,
        0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, 0x12, 0x13, 0x2F, 0x30, 0x28, 0xE0, 0x04, 0x16,
        0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, 0x34, 0x35, 0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19,
        0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5, 0x55, 0xE2, 0x2C, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E,
        0x3F, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5F, 0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59,
        0x5A, 0x5B, 0x62, 0x63, 0, 0, 0x64, 0x44, 0x45,
    };
    if (ext) switch (sc) {
        case 0x1C: return 0x58; case 0x1D: return 0xE4; case 0x38: return 0xE6;
        case 0x47: return 0x4A; case 0x48: return 0x52; case 0x49: return 0x4B;
        case 0x4B: return 0x50; case 0x4D: return 0x4F; case 0x4F: return 0x4D;
        case 0x50: return 0x51; case 0x51: return 0x4E; case 0x52: return 0x49;
        case 0x53: return 0x4C; case 0x5B: return 0xE3; case 0x5C: return 0xE7;
        case 0x35: return 0x54;
        default: return 0;
    }
    return sc < sizeof t ? t[sc] : 0;
}

static uint8_t mods_now(void)
{
    uint8_t m = 0;
    if (GetKeyState(VK_LCONTROL) & 0x8000) m |= 0x01;
    if (GetKeyState(VK_LSHIFT) & 0x8000) m |= 0x02;
    if (GetKeyState(VK_LMENU) & 0x8000) m |= 0x04;
    if (GetKeyState(VK_RCONTROL) & 0x8000) m |= 0x10;
    if (GetKeyState(VK_RSHIFT) & 0x8000) m |= 0x20;
    if (GetKeyState(VK_RMENU) & 0x8000) m |= 0x40;
    return m;
}

static uint32_t key_char(UINT vk, UINT sc)
{
    BYTE ks[256];
    WCHAR buf[4];
    int n;
    if (!GetKeyboardState(ks)) return 0;
    ks[VK_CONTROL] = ks[VK_LCONTROL] = ks[VK_RCONTROL] = 0;   /* el carácter sin Ctrl */
    n = ToUnicodeEx(vk, sc, ks, buf, 4, 4, GetKeyboardLayout(0));
    return n == 1 ? buf[0] : 0;
}

/* --- Mandos: XInput (Xbox y compatibles) -> JOY0..JOY3 ---------------- */

typedef DWORD (WINAPI *xinput_get_fn)(DWORD, XINPUT_STATE *);
static xinput_get_fn xinput_get;
static uint16_t joy_shown[4];

static void poll_pads(void)
{
    DWORD i;
    if (!xinput_get) {
        HMODULE x = LoadLibraryA("xinput1_4.dll");
        if (!x) x = LoadLibraryA("xinput9_1_0.dll");
        if (!x) return;
        xinput_get = (xinput_get_fn)(void (*)(void))GetProcAddress(x, "XInputGetState");
        if (!xinput_get) return;
    }
    for (i = 0; i < 4; i++) {
        XINPUT_STATE st;
        uint16_t j = 0;
        if (xinput_get(i, &st) == ERROR_SUCCESS) {
            WORD b = st.Gamepad.wButtons;
            j = ZXV_JOY_CONN;
            if (b & XINPUT_GAMEPAD_A) j |= ZXV_JOY_FIRE1;
            if (b & XINPUT_GAMEPAD_B) j |= ZXV_JOY_FIRE2;
            if (b & XINPUT_GAMEPAD_X) j |= ZXV_JOY_FIRE3;
            if (b & XINPUT_GAMEPAD_Y) j |= ZXV_JOY_FIRE4;
            if (b & XINPUT_GAMEPAD_LEFT_SHOULDER) j |= ZXV_JOY_L;
            if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) j |= ZXV_JOY_R;
            if (b & XINPUT_GAMEPAD_BACK) j |= ZXV_JOY_SELECT;
            if (b & XINPUT_GAMEPAD_START) j |= ZXV_JOY_START;
            if (b & XINPUT_GAMEPAD_DPAD_UP) j |= ZXV_JOY_UP;
            if (b & XINPUT_GAMEPAD_DPAD_DOWN) j |= ZXV_JOY_DOWN;
            if (b & XINPUT_GAMEPAD_DPAD_LEFT) j |= ZXV_JOY_LEFT;
            if (b & XINPUT_GAMEPAD_DPAD_RIGHT) j |= ZXV_JOY_RIGHT;
            j |= zxv_joy_axis(st.Gamepad.sThumbLX, -32768, 32767, ZXV_JOY_LEFT, ZXV_JOY_RIGHT);
            j |= zxv_joy_axis(st.Gamepad.sThumbLY, -32768, 32767, ZXV_JOY_DOWN, ZXV_JOY_UP);
        }
        if (j != joy_shown[i]) { joy_shown[i] = j; zxv_joy(M, (int)i, j); }
    }
}

/* --- Ventana ---------------------------------------------------------- */

static BITMAPINFO bmi;

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        int down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        unsigned sc = (lp >> 16) & 0xFF, hid = sc_to_hid(sc, (lp >> 24) & 1);
        if (down && (lp & (1 << 30))) return 0;          /* repetición: la hace la máquina */
        zxv_mods(M, mods_now());
        if (hid && hid < 0xE0) zxv_key(M, hid, down, down ? key_char((UINT)wp, sc) : 0);
        if (wp == VK_F4 && (GetKeyState(VK_MENU) & 0x8000)) break;
        return 0;
    }
    case WM_CHAR: case WM_SYSCHAR: case WM_DEADCHAR:
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT r;
        HDC dc = BeginPaint(h, &ps);
        GetClientRect(h, &r);
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, ZXV_OUT_W, ZXV_OUT_H, pix, &bmi,
                      DIB_RGB_COLORS, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

#define NBUF 8
static WAVEHDR wh[NBUF];
static int16_t wbuf[NBUF][ZXV_SAMPLES * 2];

static void save_bmp(const char *path)
{
    FILE *f = fopen(path, "wb");
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih = bmi.bmiHeader;
    int y;
    if (!f) { perror(path); return; }
    memset(&fh, 0, sizeof fh);
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof fh + sizeof ih;
    fh.bfSize = fh.bfOffBits + ZXV_OUT_W * ZXV_OUT_H * 4;
    ih.biHeight = ZXV_OUT_H;                 /* de abajo arriba */
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    for (y = ZXV_OUT_H - 1; y >= 0; y--) fwrite(pix + y * ZXV_OUT_W, 4, ZXV_OUT_W, f);
    fclose(f);
}

static void wav_header(FILE *f, uint32_t samples)
{
    uint32_t data = samples * 4, v;
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f);
    v = 1 | 2u << 16; fwrite(&v, 4, 1, f);
    v = 48000; fwrite(&v, 4, 1, f);
    v = 48000 * 4; fwrite(&v, 4, 1, f);
    v = 4 | 16u << 16; fwrite(&v, 4, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

static const char *rom_path, *romdisk_path;
static int trace_csr;

static void csr_hook(const rv_cpu *c, int write, uint32_t n, uint32_t v)
{
    static uint32_t seen[4096][2];
    if (seen[n][write] >= 4) return;
    seen[n][write]++;
    fprintf(stderr, "[csr %s %03x = %08x en pc %08x]\n", write ? "esc" : "lee", n, v, rv_get_pc(c));
}

#ifdef RV_STATS
/* ZXV_CTR=1: en cada lectura de minstret, los contadores del modelo de ciclos */
extern uint64_t rvs_insn, rvs_xfer_flash, rvs_xfer_ram;
static void ctr_hook(const rv_cpu *c, int write, uint32_t n, uint32_t v)
{
    if (write || (n != 0xB02 && n != 0xC02)) return;
    fprintf(stderr, "CTR ciclos %llu instr %llu saltos-flash %llu saltos-ram %llu\n",
            (unsigned long long)c->instret, (unsigned long long)rvs_insn,
            (unsigned long long)rvs_xfer_flash, (unsigned long long)rvs_xfer_ram);
}
#endif

static int load_file(const char *path, uint32_t addr, uint32_t max)
{
    static uint8_t b[0x700000];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) { perror(path); return -1; }
    n = fread(b, 1, max, f);
    fclose(f);
    return zxv_load_flash(M, addr, b, (uint32_t)n);
}

static int load_program(const char *path)
{
    if (rom_path) {                       /* la ROM: arranca en 0x1004_0000 */
        zxv_power_on(M);
        if (load_file(rom_path, 0x10040000u, 0x80000u)) return -1;
        if (romdisk_path && load_file(romdisk_path, 0x10400000u, 0x27B000u)) return -1;
        if (trace_csr) rv_csr_hook = csr_hook;
#ifdef RV_STATS
        if (getenv("ZXV_CTR")) rv_csr_hook = ctr_hook;
#endif
        zxv_start(M, 0x10040000u);
        return 0;
    }
    static uint8_t buf[240 * 1024];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) { perror(path); return -1; }
    n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    zxv_power_on(M);
    zxv_load_ram(M, 0x20034000u, buf, (uint32_t)n);
    zxv_start(M, 0x20034000u);
    return 0;
}

/* Teclea un texto en modo sin ventana: una tecla cada 4 imágenes. */
static void type_step(const char *txt, int frame)
{
    int i = frame / 4 - 60, ph = frame % 4;
    unsigned hid = 0;
    char ch;
    if (!txt || i < 0 || i >= (int)strlen(txt)) return;
    ch = txt[i];
    if (ch >= 'a' && ch <= 'z') hid = 0x04 + ch - 'a';
    else if (ch >= 'A' && ch <= 'Z') hid = 0x04 + ch - 'A';
    else if (ch >= '1' && ch <= '9') hid = 0x1E + ch - '1';
    else if (ch == '0') hid = 0x27;
    else if (ch == ' ') hid = 0x2C;
    else if (ch == '\n') hid = 0x28;
    else if (ch == '\t') hid = 0x2B;                    /* Tab */
    else if (ch == 0x1B) hid = 0x29;                    /* Esc */
    else if (ch == 0x01) hid = 0x52;                    /* \x01..\x04: arriba, abajo, izqda, dcha */
    else if (ch == 0x02) hid = 0x51;
    else if (ch == 0x03) hid = 0x50;
    else if (ch == 0x04) hid = 0x4F;
    else if (ch == 0x08) hid = 0x2A;                    /* borrar */
    else if (ch == 0x05) return;                        /* \x05: espera (4 imágenes) */
    else if (ch >= 0x11 && ch <= 0x1A) hid = 0x3A + (ch - 0x11);   /* \x11..\x1a: F1..F10 */
    else if (ch == ',') hid = 0x36;
    else if (ch == '.') hid = 0x37;
    else if (ch > ' ' && ch < 127) hid = 0x38;         /* otro signo: lo que cuenta es el carácter */
    if (!hid) return;
    if (ph == 0) zxv_key(M, hid, 1, ch >= ' ' ? (uint8_t)ch : ch == '\n' ? 13 : ch == '\t' ? 9 : ch == 0x1B ? 27 : ch == 0x08 ? 8 : 0);
    if (ph == 2) zxv_key(M, hid, 0, 0);
}

/* --wifi ESTADO: un Wi-Fi de mentira para ver los cuadros de la ROM (la
 * interfaz pasa a la 7). INFO da ESTADO; JOIN se conecta (estado 3). */
static int wifi_state = -1, wifi_scanning;
static char wifi_ssid[33] = "PRUEBA";
static int wifi_sim(void *u, int op, uint8_t *b, uint32_t len)
{
    static const struct { const char *n; int8_t dbm; uint8_t lock, ch; } nets[] = {
        { "PRUEBA", -48, 1, 6 }, { "Vecino_5G", -71, 1, 11 }, { "Abierta", -80, 0, 1 } };
    unsigned i;
    (void)u;
    fprintf(stderr, "wifi op %d len %u\n", op, len);
    switch (op) {
    case 0:
        memset(b, 0, 96);
        b[0] = (uint8_t)wifi_state; b[1] = (uint8_t)wifi_scanning; b[2] = (uint8_t)(int8_t)-48;
        b[4] = 0;
        strcpy((char *)b + 12, wifi_ssid);
        strcpy((char *)b + 45, "192.168.1.50");
        strcpy((char *)b + 61, "ZX-V-1A2B");
        if (wifi_scanning) wifi_scanning--;
        return 0;
    case 1: wifi_scanning = 3; return 0;
    case 2:
        memset(b, 0, 360);
        for (i = 0; i < 3; i++) {
            strcpy((char *)b + 36 * i, nets[i].n);
            b[36 * i + 33] = (uint8_t)nets[i].dbm; b[36 * i + 34] = nets[i].lock; b[36 * i + 35] = nets[i].ch;
        }
        return 3;
    case 3:
        if (len) { strncpy(wifi_ssid, (const char *)b, 32); wifi_ssid[32] = 0; }
        fprintf(stderr, "wifi join \"%s\"\n", wifi_ssid);   /* sin la contraseña */
        wifi_state = 3; return 0;
    case 4: wifi_ssid[0] = 0; wifi_state = 1; return 0;
    case 5: return -9;
    case 6: return 0;
    }
    return -17;
}

int main(int argc, char **argv)
{
    zxv_host h;
    int i;
    unsigned long prefs_init = 0;
    int no_kbd = 0;
    memset(&h, 0, sizeof h);
    h.fault = fault;
    h.clock_get = clock_get;
    h.service = service;
    for (;;) {
        if (argc >= 3 && !strcmp(argv[1], "--sd")) {          /* --sd CARPETA: la tarjeta */
            if (!(h.sd = fs_win_init(argv[2]))) { fprintf(stderr, "no puedo usar %s\n", argv[2]); return 1; }
        } else if (argc >= 3 && !strcmp(argv[1], "--rom")) rom_path = argv[2];
        else if (argc >= 3 && !strcmp(argv[1], "--romdisk")) romdisk_path = argv[2];
        else if (argc >= 3 && !strcmp(argv[1], "--prefs")) prefs_init = strtoul(argv[2], 0, 0);
        else if (argc >= 3 && !strcmp(argv[1], "--wifi")) { wifi_state = atoi(argv[2]); h.wifi = wifi_sim; }
        else if (argc >= 2 && !strcmp(argv[1], "--no-keyboard")) { no_kbd = 1; argc--; argv++; continue; }   /* KBD_INFO */
        else if (argc >= 2 && !strcmp(argv[1], "--trace-csr")) { trace_csr = 1; argc--; argv++; continue; }
        else break;
        argc -= 2; argv += 2;
    }
    M = (zxv_machine *)calloc(1, sizeof *M);
    lut = (uint32_t *)malloc(65536 * 4);
    for (i = 0; i < 65536; i++) lut[i] = zxv_rgb565_to_rgb888((uint16_t)i);
    if (!M || !lut || zxv_init(M, &h)) { fprintf(stderr, "sin memoria\n"); return 1; }
    M->prefs = prefs_init;
    if (no_kbd) zxv_keyboard(M, 0);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = ZXV_OUT_W;
    bmi.bmiHeader.biHeight = -ZXV_OUT_H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    if (argc >= 6 && !strcmp(argv[1], "--headless")) {
        int n = atoi(argv[2]);
        const char *txt = NULL;
        int joy_n = -1, joy_bits = 0, k;
        for (k = 6; k + 1 < argc; k++) {
            if (!strcmp(argv[k], "--type")) txt = argv[++k];
            else if (!strcmp(argv[k], "--joy") && k + 2 < argc) { joy_n = atoi(argv[k + 1]); joy_bits = (int)strtol(argv[k + 2], NULL, 0); k += 2; }
        }
        FILE *w = fopen(argv[5], "wb");
        LARGE_INTEGER q0, q1, qf;
        if (!w || load_program(argv[3])) return 1;
        wav_header(w, 0);
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        for (i = 0; i < n; i++) {
            type_step(txt, i);
            if (i == 10 && joy_n >= 0) zxv_joy(M, joy_n, (uint16_t)joy_bits);
            zxv_frame(M);
            fwrite(M->audio, 4, ZXV_SAMPLES, w);
            if (exited >= 0) { n = i + 1; break; }
        }
        QueryPerformanceCounter(&q1);
        fseek(w, 0, SEEK_SET);
        wav_header(w, (uint32_t)n * ZXV_SAMPLES);
        fclose(w);
        convert();
        save_bmp(argv[4]);
        printf("%d imágenes en %.2f s, %llu instrucciones, pc 0x%08x%s\n", n,
               (double)(q1.QuadPart - q0.QuadPart) / qf.QuadPart,
               (unsigned long long)M->cpu.instret, rv_get_pc(&M->cpu), M->faulted ? " (FALLO)" : "");
#ifdef RV_STATS
        printf("ciclos %llu instr %llu saltos-flash %llu saltos-ram %llu\n",
               (unsigned long long)M->cpu.instret, (unsigned long long)rvs_insn,
               (unsigned long long)rvs_xfer_flash, (unsigned long long)rvs_xfer_ram);
#endif
        if (exited >= 0) printf("salida %d\n", exited);
        return M->faulted ? 1 : exited > 0 ? exited : 0;
    }
    if (argc < 2) { fprintf(stderr, "uso: zxv_pc programa.bin\n"); return 2; }
    if (load_program(argv[1])) return 1;

    {
        WNDCLASSW wc;
        HWND win;
        RECT r = { 0, 0, ZXV_OUT_W * 2, ZXV_OUT_H * 2 };
        HWAVEOUT wo;
        WAVEFORMATEX wf;
        LARGE_INTEGER qf, next, now;
        MSG msg;
        int b = 0, quit = 0;

        memset(&wc, 0, sizeof wc);
        wc.lpfnWndProc = wndproc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.lpszClassName = L"zxvpi";
        RegisterClassW(&wc);
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        win = CreateWindowW(L"zxvpi", L"ZXV-Pi (máquina no oficial compatible con ZX-V)",
                            WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                            r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
        memset(&wf, 0, sizeof wf);
        wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 48000;
        wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 48000 * 4;
        if (waveOutOpen(&wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) wo = NULL;
        for (i = 0; i < NBUF; i++) {
            wh[i].lpData = (LPSTR)wbuf[i];
            wh[i].dwBufferLength = sizeof wbuf[i];
            wh[i].dwFlags = WHDR_DONE;
        }
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&next);
        while (!quit) {
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) quit = 1;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            poll_pads();
            zxv_frame(M);
            convert();
            InvalidateRect(win, NULL, FALSE);
            if (wo && (wh[b].dwFlags & WHDR_DONE)) {
                if (wh[b].dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wo, &wh[b], sizeof wh[b]);
                memcpy(wbuf[b], M->audio, sizeof wbuf[b]);
                wh[b].dwFlags = 0;
                waveOutPrepareHeader(wo, &wh[b], sizeof wh[b]);
                waveOutWrite(wo, &wh[b], sizeof wh[b]);
                b = (b + 1) % NBUF;
            }
            next.QuadPart += qf.QuadPart / 60;
            QueryPerformanceCounter(&now);
            if (next.QuadPart > now.QuadPart)
                Sleep((DWORD)((next.QuadPart - now.QuadPart) * 1000 / qf.QuadPart));
            else if (now.QuadPart - next.QuadPart > qf.QuadPart / 4) next = now;
        }
        if (wo) { waveOutReset(wo); waveOutClose(wo); }
    }
    return 0;
}
