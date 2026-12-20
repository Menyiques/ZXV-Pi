#ifndef FS_WIN_H
#define FS_WIN_H
#include "../core/zxv_fs.h"
/* La tarjeta es la carpeta (la crea si no existe). NULL si no se puede. */
const zxv_fsops *fs_win_init(const char *folder);
#endif
