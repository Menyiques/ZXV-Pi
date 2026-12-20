/*
 * zxv_fs.h -- los ficheros de la máquina (spec §7.7): las funciones de la
 * interfaz con la plataforma (fs_open... fs_closedir) sobre un "motor" que da
 * el anfitrión (una carpeta del PC, FatFs en la Pi).
 *
 * Aquí: unidades (SD:, ROM:, EXT:), rutas y carpeta actual, nombres válidos,
 * límites (8 ficheros y 4 carpetas por unidad), números de descriptor,
 * listados en orden alfabético, buffers de la CPU y códigos de error. El motor
 * solo ve rutas absolutas ya limpias ("/a/b", "/" la raíz) y no distingue
 * mayúsculas (como FAT).
 */
#ifndef ZXV_FS_H
#define ZXV_FS_H
#include <stdint.h>

#define ZXV_E_NOENT    (-1)
#define ZXV_E_EXIST    (-2)
#define ZXV_E_NAME     (-3)
#define ZXV_E_NOTDIR   (-4)
#define ZXV_E_ISDIR    (-5)
#define ZXV_E_NOTEMPTY (-6)
#define ZXV_E_BADF     (-7)
#define ZXV_E_MFILE    (-8)
#define ZXV_E_ACCESS   (-9)
#define ZXV_E_FAULT    (-10)
#define ZXV_E_IO       (-11)
#define ZXV_E_NOCARD   (-12)
#define ZXV_E_NOSPC    (-13)
#define ZXV_E_RANGE    (-15)
#define ZXV_E_INVAL    (-17)
#define ZXV_E_OFFLINE  (-18)

#define ZXV_FO_READ    0x01u
#define ZXV_FO_WRITE   0x02u
#define ZXV_FO_CREATE  0x04u
#define ZXV_FO_TRUNC   0x08u
#define ZXV_FO_APPEND  0x10u

#define ZXV_FS_FILES   8
#define ZXV_FS_DIRS    4
#define ZXV_FS_PATH    256

typedef int (*zxv_fs_listcb)(void *ctx, const char *name, uint32_t size, uint32_t attr);

/* El motor: devuelven >= 0 o un ZXV_E_*. */
typedef struct zxv_fsops {
    int (*open)(void *u, const char *path, unsigned mode, void **h);   /* mode: ZXV_FO_* */
    int (*read)(void *u, void *h, void *buf, uint32_t n);
    int (*write)(void *u, void *h, const void *buf, uint32_t n);
    int (*seek)(void *u, void *h, int32_t off, int whence);          /* la posición nueva */
    int (*close)(void *u, void *h);
    int (*stat)(void *u, const char *path, uint32_t *size, uint32_t *attr);
    int (*remove)(void *u, const char *path);                        /* fichero o carpeta vacía */
    int (*rename)(void *u, const char *from, const char *to);
    int (*mkdir)(void *u, const char *path);
    int (*list)(void *u, const char *path, zxv_fs_listcb cb, void *ctx);   /* sin ocultos */
    void *user;
} zxv_fsops;

typedef struct {
    char name[64];
    uint32_t size, attr;
} zxv_fs_entry;

#define ZXV_FS_DRIVES  3             /* SD:, ROM:, EXT: */

typedef struct zxv_fs {
    const zxv_fsops *sd;              /* NULL: no hay tarjeta */
    const zxv_fsops *drv[ZXV_FS_DRIVES];  /* el motor de cada unidad (lo pone zxv_fs_call) */
    int  cwd_drive;                   /* 0 SD, 1 ROM, 2 EXT */
    char cwd[ZXV_FS_PATH];
    /* Descriptores: ficheros 0-7 SD, 8-15 ROM, 16-23 EXT; carpetas 0-3, 4-7, 8-11 */
    struct { void *h; int used; unsigned mode; char path[ZXV_FS_PATH]; } f[ZXV_FS_DRIVES][ZXV_FS_FILES];
    struct { zxv_fs_entry *e; uint32_t n, pos; int used; } d[ZXV_FS_DRIVES][ZXV_FS_DIRS];
} zxv_fs;

struct zxv_machine;
void zxv_fs_reset(struct zxv_machine *m);          /* cierra todo, carpeta actual = SD:/ */
int  zxv_fs_call(struct zxv_machine *m, unsigned n);  /* n = 0..13: fs_open... fs_closedir */

#endif
