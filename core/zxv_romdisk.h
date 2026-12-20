/*
 * zxv_romdisk.h -- la unidad ROM: (solo lectura) sobre romdisk.bin en memoria.
 *
 * El formato ("ZXVROMD1"), tal como viene el fichero:
 *   0x00  "ZXVROMD1", u32 tamaño total, u32 número de entradas
 *   0x10  entradas de 80 bytes; la 0 es la raíz:
 *         char nombre[64]; u32 attr (bit 0 carpeta); u32 tamaño;
 *         u32 posición de los datos (carpeta: índice del primer hijo);
 *         u32 0 (carpeta: número de hijos)
 */
#ifndef ZXV_ROMDISK_H
#define ZXV_ROMDISK_H
#include "zxv_fs.h"

typedef struct zxv_romdisk {
    const uint8_t *p;
    uint32_t size, n;
    zxv_fsops ops;
} zxv_romdisk;

/* 0 si p es un disco ROM válido; rd->ops queda listo. */
int zxv_romdisk_init(zxv_romdisk *rd, const uint8_t *p, uint32_t avail);

#endif
