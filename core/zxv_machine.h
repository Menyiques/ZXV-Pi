/*
 * zxv_machine.h -- la máquina ZX-V alrededor de la CPU RV32: área de sistema,
 * vídeo (spec §4), sonido (§5), entrada (§6) e interfaz con la plataforma
 * (§7.1, versión 7). Implementación no oficial a partir de la especificación
 * (CC BY 4.0, cronomantic); el sintetizador de sonido es el del SDK (MIT).
 *
 * Portable: no sabe nada del anfitrión. El anfitrión (PC o Pi) llama a
 * zxv_frame() 60 veces por segundo, enseña la imagen (RGB565, 640x480) y
 * manda el sonido (800 muestras estéreo por imagen), y le pasa el teclado.
 */
#ifndef ZXV_MACHINE_H
#define ZXV_MACHINE_H

#include <stdint.h>
#include "rv32.h"
#include "zxv_fs.h"
#include "zxv_romdisk.h"
#include "../third_party/zxv_sdk/sound/sndsynth.h"

#define ZXV_OUT_W        640
#define ZXV_OUT_H        480
#define ZXV_CPU_HZ       144000000u
#define ZXV_SAMPLES      800              /* 48 kHz / 60 */
#define ZXV_SLICES       16               /* trozos de CPU por imagen */
#define ZXV_MAX_EVENTS   4096

/* Interfaz con la plataforma (0x2000_1240): número de servicio custom-0 de
 * cada ranura. Las ranuras están en la zona de firmware (0x1000_0000). */
#define ZXV_PIF_SVC      0x200
#define ZXV_PIF_SLOTS    26               /* hasta +0x64 */

typedef struct zxv_host {
    /* Todas opcionales. */
    int  (*clock_get)(void *u, uint8_t c[8]);       /* 0, o -16 sin hora */
    int  (*clock_set)(void *u, const uint8_t c[8]);
    void (*prefs_changed)(void *u, uint32_t prefs, uint32_t lang);
    /* El Wi-Fi (interfaz v7, ZXV_PIF_WIFI): op y buf (len bytes de la RAM,
     * o NULL); da lo que la ROM espera. Si está, la versión es la 7. */
    int  (*wifi)(void *u, int op, uint8_t *buf, uint32_t len);
    void (*fault)(void *u, uint32_t cause, uint32_t tval, uint32_t pc);
    int  (*service)(void *u, rv_cpu *c, int n);      /* custom-0 que no son de la interfaz */
    int  (*run)(rv_cpu *c, int32_t budget);          /* rv_run o jit_run */
    void (*flush)(rv_cpu *c);                        /* tras cargar código */
    void (*inval)(rv_cpu *c, uint32_t addr, uint32_t len);   /* RAM escrita desde fuera */
    const zxv_fsops *sd;                             /* la tarjeta, o NULL */
    void *user;
} zxv_host;

typedef struct zxv_machine {
    rv_cpu cpu;
    zxv_host host;

    /* tiempo */
    uint64_t frame;                 /* imágenes desde el encendido */
    uint64_t t_us;                  /* hora de la máquina al empezar el trozo */
    uint64_t slice_instret;         /* instret al empezar el trozo */
    uint32_t slice_us;
    int      halted;                /* WFI hasta la siguiente interrupción */
    int      faulted;

    /* sonido */
    sndsynth_t snd;
    uint8_t  smpmem[SMP_SOUND_MEM];
    uint64_t sample0;               /* número de la primera muestra de la imagen */
    uint8_t  sh_regs[SND_ALL];      /* lo ya escrito (AY_REGS, SMP_REGS) */
    uint8_t  no_kbd;                /* KBD_INFO: 1, sin teclado (zxv_keyboard) */
    uint8_t  sh_ctl[5];             /* STEREO VOLUME AFLAGS SMPVOL AY_ATTEN vistos */
    uint32_t ev[ZXV_MAX_EVENTS];
    uint32_t ev_seq[ZXV_MAX_EVENTS];
    unsigned nev;
    uint8_t  beep_direct[ZXV_SLICES];
    uint8_t  beep_q;                /* nivel de la cola */
    uint16_t beep_qchg_pos[ZXV_MAX_EVENTS];
    uint8_t  beep_qchg_val[ZXV_MAX_EVENTS];
    unsigned nbq;
    uint16_t beeper[ZXV_SAMPLES];
    uint32_t audio[ZXV_SAMPLES];    /* la salida de la imagen: L bits 0-15 */

    /* entrada */
    uint8_t  hid_down[32];
    uint8_t  mods;
    uint8_t  matrix_keys[40];       /* cuenta de pulsaciones por tecla de la matriz */
    uint16_t rep_code;              /* tecla que se repite en la cola */
    unsigned rep_hid;
    unsigned rep_frames;
    uint8_t  punct_hid[256];        /* tecla HID -> tecla de la matriz de su signo (+1) */
    uint8_t  punct_shift_hold;      /* Shift usado para un signo: no pulsa CS */

    /* estado de la plataforma */
    uint32_t lang, prefs;
    int32_t  clock_off_s;           /* si el anfitrión no da reloj */
    int      clock_set_ok;
    uint32_t boot_pc;

    zxv_fs   fs;
    zxv_romdisk romdisk;      /* ROM: sobre la flash en 0x1040_0000 */

    /* imagen */
    uint16_t fb[ZXV_OUT_W * ZXV_OUT_H];
} zxv_machine;

int  zxv_init(zxv_machine *m, const zxv_host *h);   /* reserva la CPU */
void zxv_power_on(zxv_machine *m);                  /* memoria a cero, registros de serie */
int  zxv_load_flash(zxv_machine *m, uint32_t addr, const void *p, uint32_t n);
int  zxv_load_ram(zxv_machine *m, uint32_t addr, const void *p, uint32_t n);
void zxv_start(zxv_machine *m, uint32_t pc);

/* Una imagen: CPU, colas de sonido, VBLANK; deja m->fb y m->audio. */
void zxv_frame(zxv_machine *m);

/* Teclado: código de uso HID, pulsada o no, y el carácter que da (Unicode,
 * 0 si ninguno) según la distribución del anfitrión. */
void zxv_key(zxv_machine *m, unsigned hid, int down, uint32_t ch);
/* KBD_INFO (ZX-V 1.3.0): present 0, no hay ningún teclado; se conserva en los
 * reinicios. Sin llamarla vale 0: lo hay, o no se sabe. */
void zxv_keyboard(zxv_machine *m, int present);
void zxv_mods(zxv_machine *m, uint8_t mods);       /* bits HID: LCtrl LShift LAlt LGui RCtrl... */
void zxv_joy(zxv_machine *m, int n, uint16_t bits);
void zxv_mouse(zxv_machine *m, int dx, int dy, int wheel, uint8_t buttons);

uint32_t zxv_time_us(zxv_machine *m);

/* Para los anfitriones: RGB565 a XRGB8888 con la curva de la spec §4.1. */
uint32_t zxv_rgb565_to_rgb888(uint16_t c);

#endif
