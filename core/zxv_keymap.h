/*
 * zxv_keymap.h -- el carácter que da una tecla (uso HID) en una distribución
 * de teclado, para los anfitriones sin sistema operativo (la Pi). Las teclas
 * muertas (acentos) no dan nada: la letra siguiente sale sin acento (spec §6.2).
 */
#ifndef ZXV_KEYMAP_H
#define ZXV_KEYMAP_H
#include <stdint.h>

enum { ZXV_KB_ES = 0, ZXV_KB_US = 1 };

/* mods: los bits HID (Ctrl 0x11, Shift 0x22, Alt 0x04, AltGr 0x40). */
uint32_t zxv_key_char(int layout, unsigned hid, uint8_t mods, int numlock);

#endif
