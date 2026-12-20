/*
 * zxv_joy.h -- el registro JOYn de un mando (spec §6.3) a partir de lo que dan
 * los controladores del anfitrión.
 *
 *   bit 0 derecha, 1 izquierda, 2 abajo, 3 arriba, 4 fuego 1, 5 fuego 2,
 *   6 fuego 3, 7 Start, 8 Select, 9 fuego 4, 10 L, 11 R, 15 conectado.
 */
#ifndef ZXV_JOY_H
#define ZXV_JOY_H
#include <stdint.h>

#define ZXV_JOY_RIGHT  0x0001u
#define ZXV_JOY_LEFT   0x0002u
#define ZXV_JOY_DOWN   0x0004u
#define ZXV_JOY_UP     0x0008u
#define ZXV_JOY_FIRE1  0x0010u
#define ZXV_JOY_FIRE2  0x0020u
#define ZXV_JOY_FIRE3  0x0040u
#define ZXV_JOY_START  0x0080u
#define ZXV_JOY_SELECT 0x0100u
#define ZXV_JOY_FIRE4  0x0200u
#define ZXV_JOY_L      0x0400u
#define ZXV_JOY_R      0x0800u
#define ZXV_JOY_CONN   0x8000u

/* Dirección de un eje: pasado un cuarto de su recorrido. */
static inline uint16_t zxv_joy_axis(int v, int min, int max, uint16_t neg, uint16_t pos)
{
    int c2 = min + max, q = (max - min) / 2;     /* centro x2, un cuarto x2 */
    if (max <= min) return 0;
    if (2 * v < c2 - q) return neg;
    if (2 * v > c2 + q) return pos;
    return 0;
}

/* Un "hat" HID: 0 arriba, 1 arriba-derecha... 7 arriba-izquierda; otro, suelto. */
static inline uint16_t zxv_joy_hat(int h)
{
    static const uint16_t t[8] = {
        ZXV_JOY_UP, ZXV_JOY_UP | ZXV_JOY_RIGHT, ZXV_JOY_RIGHT, ZXV_JOY_DOWN | ZXV_JOY_RIGHT,
        ZXV_JOY_DOWN, ZXV_JOY_DOWN | ZXV_JOY_LEFT, ZXV_JOY_LEFT, ZXV_JOY_UP | ZXV_JOY_LEFT,
    };
    return h >= 0 && h < 8 ? t[h] : 0;
}

/* Un mando genérico: los botones 1-4 son los fuegos, el 5 L, el 6 R, el 9
 * Select y el 10 Start (bit 0 = botón 1). */
static inline uint16_t zxv_joy_generic_buttons(uint32_t b)
{
    uint16_t j = 0;
    if (b & 0x001) j |= ZXV_JOY_FIRE1;
    if (b & 0x002) j |= ZXV_JOY_FIRE2;
    if (b & 0x004) j |= ZXV_JOY_FIRE3;
    if (b & 0x008) j |= ZXV_JOY_FIRE4;
    if (b & 0x010) j |= ZXV_JOY_L;
    if (b & 0x020) j |= ZXV_JOY_R;
    if (b & 0x100) j |= ZXV_JOY_SELECT;
    if (b & 0x200) j |= ZXV_JOY_START;
    return j;
}

#endif
