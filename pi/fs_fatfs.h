#ifndef FS_FATFS_H
#define FS_FATFS_H
extern "C" {
#include "zxv_fs.h"
}
// La tarjeta de la máquina en la carpeta pRoot ("SD:/zxv"), ya montada con
// f_mount. La crea si no está. 0 si no se puede.
const zxv_fsops *fs_fatfs_init (const char *pRoot);
// Cierra (y así vuelca a la tarjeta) los ficheros que la máquina tenga
// abiertos: para el apagado ordenado. Después no se puede seguir usando.
void fs_fatfs_close_all (void);
#endif
