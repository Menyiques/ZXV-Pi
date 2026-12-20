/* zxv_keymap.c -- ver zxv_keymap.h */
#include "zxv_keymap.h"

typedef struct { uint8_t hid; uint16_t n, s, g; } kdef;   /* normal, Shift, AltGr */

static const kdef es[] = {
    { 0x1E, '1', '!', '|' }, { 0x1F, '2', '"', '@' }, { 0x20, '3', 0xB7, '#' },
    { 0x21, '4', '$', '~' }, { 0x22, '5', '%', 0x20AC }, { 0x23, '6', '&', 0xAC },
    { 0x24, '7', '/', 0 }, { 0x25, '8', '(', 0 }, { 0x26, '9', ')', 0 }, { 0x27, '0', '=', 0 },
    { 0x2D, '\'', '?', 0 }, { 0x2E, 0xA1, 0xBF, 0 },
    { 0x2F, 0, 0, '[' },                 /* ` ^ muertas */
    { 0x30, '+', '*', ']' },
    { 0x33, 0xF1, 0xD1, 0 },             /* ñ Ñ */
    { 0x34, 0, 0, '{' },                 /* ´ ¨ muertas */
    { 0x31, 0xE7, 0xC7, '}' }, { 0x32, 0xE7, 0xC7, '}' },
    { 0x35, 0xBA, 0xAA, '\\' },
    { 0x36, ',', ';', 0 }, { 0x37, '.', ':', 0 }, { 0x38, '-', '_', 0 },
    { 0x64, '<', '>', 0 },
};

static const kdef us[] = {
    { 0x1E, '1', '!', 0 }, { 0x1F, '2', '@', 0 }, { 0x20, '3', '#', 0 }, { 0x21, '4', '$', 0 },
    { 0x22, '5', '%', 0 }, { 0x23, '6', '^', 0 }, { 0x24, '7', '&', 0 }, { 0x25, '8', '*', 0 },
    { 0x26, '9', '(', 0 }, { 0x27, '0', ')', 0 }, { 0x2D, '-', '_', 0 }, { 0x2E, '=', '+', 0 },
    { 0x2F, '[', '{', 0 }, { 0x30, ']', '}', 0 }, { 0x31, '\\', '|', 0 }, { 0x32, '\\', '|', 0 },
    { 0x33, ';', ':', 0 }, { 0x34, '\'', '"', 0 }, { 0x35, '`', '~', 0 },
    { 0x36, ',', '<', 0 }, { 0x37, '.', '>', 0 }, { 0x38, '/', '?', 0 }, { 0x64, '\\', '|', 0 },
};

uint32_t zxv_key_char(int layout, unsigned hid, uint8_t mods, int numlock)
{
    int shift = (mods & 0x22) != 0, altgr = (mods & 0x40) != 0 || ((mods & 0x11) && (mods & 0x04));
    const kdef *t = layout == ZXV_KB_US ? us : es;
    unsigned n = layout == ZXV_KB_US ? sizeof us / sizeof us[0] : sizeof es / sizeof es[0], i;

    if (hid >= 0x04 && hid <= 0x1D) {
        if (altgr) return layout == ZXV_KB_ES && hid == 0x08 ? 0x20AC : 0;   /* AltGr+E = € */
        return (uint32_t)((shift ? 'A' : 'a') + hid - 0x04);
    }
    if (hid == 0x2C) return ' ';
    /* Teclado numérico */
    if (hid == 0x54) return '/';
    if (hid == 0x55) return '*';
    if (hid == 0x56) return '-';
    if (hid == 0x57) return '+';
    if (numlock) {
        if (hid >= 0x59 && hid <= 0x61) return '1' + hid - 0x59;
        if (hid == 0x62) return '0';
        if (hid == 0x63) return layout == ZXV_KB_ES ? ',' : '.';
    }
    for (i = 0; i < n; i++)
        if (t[i].hid == hid) return altgr ? t[i].g : shift ? t[i].s : t[i].n;
    return 0;
}
