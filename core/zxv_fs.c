/* zxv_fs.c -- ver zxv_fs.h */
#include "zxv_machine.h"
#include <string.h>

void *rv_host_alloc(size_t n);
void  rv_host_free(void *p);

enum { D_SD = 0, D_ROM = 1, D_EXT = 2 };

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int casecmp(const char *a, const char *b)
{
    for (; *a && lower(*a) == lower(*b); a++, b++) {}
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}

/* --- La memoria de la CPU --------------------------------------------- */

static uint8_t *ram_buf(struct zxv_machine *m, uint32_t a, uint32_t n)
{
    uint32_t o = a - RV_RAM_BASE;
    if (o >= RV_RAM_SIZE || n > RV_RAM_SIZE - o) return NULL;
    return m->cpu.ram + o;
}

/* Para leer: la RAM o la flash desde la ROM (0x1004_0000). */
static const uint8_t *src_buf(struct zxv_machine *m, uint32_t a, uint32_t n)
{
    uint32_t o;
    const uint8_t *p = ram_buf(m, a, n);
    if (p) return p;
    o = a - 0x10040000u;
    if (a >= 0x10040000u && o < RV_FLASH_SIZE - 0x40000u && n <= RV_FLASH_SIZE - 0x40000u - o)
        return m->cpu.flash + 0x40000u + o;
    return NULL;
}

/* Una cadena de la CPU (hasta 255 caracteres y su 0). */
static int guest_str(struct zxv_machine *m, uint32_t a, char *out)
{
    unsigned i;
    for (i = 0; i < ZXV_FS_PATH; i++) {
        const uint8_t *p = src_buf(m, a + i, 1);
        if (!p) return ZXV_E_FAULT;
        out[i] = (char)*p;
        if (!*p) return (int)i;
    }
    return ZXV_E_NAME;
}

/* --- Rutas ------------------------------------------------------------ */

static int valid_name(const char *s, unsigned n)
{
    unsigned i;
    if (n == 0 || n > 63) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c > 0x7E || strchr("\\:*?\"<>|/", c)) return 0;
    }
    return s[n - 1] != ' ' && s[n - 1] != '.';
}

/* Nombre de la CPU -> unidad y ruta absoluta limpia ("/" la raíz). */
static int resolve(zxv_fs *fs, const char *in, int *drive, char *out)
{
    static const struct { const char *p; int d; } pre[] = { { "sd:", D_SD }, { "rom:", D_ROM }, { "ext:", D_EXT } };
    unsigned i, len = 1;
    const char *s = in;
    *drive = fs->cwd_drive;
    strcpy(out, fs->cwd);
    for (i = 0; i < 3; i++) {
        unsigned k = (unsigned)strlen(pre[i].p), j;
        for (j = 0; j < k && lower((unsigned char)in[j]) == pre[i].p[j]; j++) {}
        if (j == k) { *drive = pre[i].d; strcpy(out, "/"); s = in + k; break; }
    }
    if (*s == '/') strcpy(out, "/");
    len = (unsigned)strlen(out);
    while (*s) {
        const char *e = s;
        unsigned n;
        while (*e && *e != '/') e++;
        n = (unsigned)(e - s);
        if (n == 0 || (n == 1 && s[0] == '.')) {
        } else if (n == 2 && s[0] == '.' && s[1] == '.') {
            if (len > 1) {                       /* sube; en la raíz se queda */
                while (len > 1 && out[len - 1] != '/') len--;
                if (len > 1) len--;
                out[len] = 0;
            }
        } else {
            if (!valid_name(s, n)) return ZXV_E_NAME;
            if (len + (len > 1) + n > ZXV_FS_PATH - 1) return ZXV_E_NAME;
            if (len > 1) out[len++] = '/';
            memcpy(out + len, s, n);
            len += n;
            out[len] = 0;
        }
        s = *e ? e + 1 : e;
    }
    return 0;
}

static int drive_err(int drive)
{
    return drive == D_SD ? ZXV_E_NOCARD : drive == D_ROM ? ZXV_E_NOENT : ZXV_E_OFFLINE;
}

/* Resuelve el nombre de la CPU en x[reg]: unidad con motor y ruta. */
static int arg_path(struct zxv_machine *m, int reg, char *path, int *drive)
{
    char name[ZXV_FS_PATH];
    int r = guest_str(m, m->cpu.x[reg], name);
    if (r < 0) return r;
    r = resolve(&m->fs, name, drive, path);
    if (r < 0) return r;
    if (!m->fs.drv[*drive]) return drive_err(*drive);
    return 0;
}

static int is_open(zxv_fs *fs, int drive, const char *path)
{
    unsigned i;
    for (i = 0; i < ZXV_FS_FILES; i++)
        if (fs->f[drive][i].used && !casecmp(fs->f[drive][i].path, path)) return 1;
    return 0;
}

/* --- Listados --------------------------------------------------------- */

typedef struct { zxv_fs_entry *e; uint32_t n, max; } listctx;

static int list_cb(void *ctx, const char *name, uint32_t size, uint32_t attr)
{
    listctx *l = (listctx *)ctx;
    unsigned n = (unsigned)strlen(name);
    if (!valid_name(name, n)) return 0;          /* no cumple las reglas: no sale */
    if (l->e && l->n < l->max) {
        memcpy(l->e[l->n].name, name, n + 1);
        l->e[l->n].size = size;
        l->e[l->n].attr = attr & 1;
    }
    l->n++;
    return 0;
}

static void sort_entries(zxv_fs_entry *e, uint32_t n)
{
    uint32_t i, j;
    for (i = 1; i < n; i++) {                   /* inserción: las carpetas son pequeñas */
        zxv_fs_entry t = e[i];
        for (j = i; j > 0 && casecmp(e[j - 1].name, t.name) > 0; j--) e[j] = e[j - 1];
        e[j] = t;
    }
}

/* La grafía real de cada parte de la ruta (la del disco). */
typedef struct { const char *want; unsigned n; char *dst; } canonctx;

static int canon_cb(void *ctx, const char *name, uint32_t size, uint32_t attr)
{
    canonctx *k = (canonctx *)ctx;
    unsigned i;
    (void)size; (void)attr;
    for (i = 0; i < k->n && name[i] && lower((unsigned char)name[i]) == lower((unsigned char)k->want[i]); i++) {}
    if (i == k->n && !name[i]) memcpy(k->dst, name, k->n);
    return 0;
}

static void canon(const zxv_fsops *D, char *path)
{
    char *s = path + 1;
    while (*s) {
        char *e = s, save;
        canonctx k;
        while (*e && *e != '/') e++;
        k.want = s; k.n = (unsigned)(e - s); k.dst = s;
        save = *s;
        *(s - 1) = 0;                            /* la carpeta de arriba */
        D->list(D->user, s - 1 == path ? "/" : path, canon_cb, &k);
        *(s - 1) = '/';
        (void)save;
        s = *e ? e + 1 : e;
    }
}

/* --- Las funciones ---------------------------------------------------- */

static void put_dirent(uint8_t *p, const char *name, uint32_t size, uint32_t attr)
{
    memset(p, 0, 72);
    strncpy((char *)p, name, 63);
    memcpy(p + 64, &size, 4);
    memcpy(p + 68, &attr, 4);
}

static int f_open(struct zxv_machine *m)
{
    zxv_fs *fs = &m->fs;
    char path[ZXV_FS_PATH];
    unsigned mode = m->cpu.x[11], i;
    uint32_t size, attr;
    const zxv_fsops *D;
    int drive, r = arg_path(m, 10, path, &drive);
    if (r < 0) return r;
    D = fs->drv[drive];
    if (!(mode & (ZXV_FO_READ | ZXV_FO_WRITE)) || (mode & ~0x1Fu) ||
        ((mode & (ZXV_FO_CREATE | ZXV_FO_TRUNC | ZXV_FO_APPEND)) && !(mode & ZXV_FO_WRITE)))
        return ZXV_E_ACCESS;
    r = D->stat(D->user, path, &size, &attr);
    if (r == 0 && (attr & 1)) return ZXV_E_ISDIR;
    if (r < 0 && r != ZXV_E_NOENT) return r;
    if (r == ZXV_E_NOENT && !(mode & ZXV_FO_CREATE)) return r;
    if ((mode & ZXV_FO_WRITE) && drive == D_ROM) return ZXV_E_ACCESS;
    if ((mode & ZXV_FO_WRITE) && is_open(fs, drive, path)) return ZXV_E_ACCESS;
    for (i = 0; i < ZXV_FS_FILES && fs->f[drive][i].used; i++) {}
    if (i == ZXV_FS_FILES) return ZXV_E_MFILE;
    r = D->open(D->user, path, mode, &fs->f[drive][i].h);
    if (r < 0) return r;
    fs->f[drive][i].used = 1;
    fs->f[drive][i].mode = mode;
    strcpy(fs->f[drive][i].path, path);
    return drive * 8 + (int)i;
}

/* Descriptor -> unidad y hueco. */
static int file_slot(zxv_fs *fs, uint32_t f, int *drive)
{
    if (f >= ZXV_FS_DRIVES * 8 || f % 8 >= ZXV_FS_FILES) return ZXV_E_BADF;
    *drive = (int)(f / 8);
    return fs->f[*drive][f % 8].used ? (int)(f % 8) : ZXV_E_BADF;
}

static int dir_slot(zxv_fs *fs, uint32_t d, int *drive)
{
    if (d >= ZXV_FS_DRIVES * 4 || d % 4 >= ZXV_FS_DIRS) return ZXV_E_BADF;
    *drive = (int)(d / 4);
    return fs->d[*drive][d % 4].used ? (int)(d % 4) : ZXV_E_BADF;
}

static void attach_drives(struct zxv_machine *m)
{
    zxv_fs *fs = &m->fs;
    fs->drv[D_SD] = fs->sd;
    if (!m->romdisk.p)
        zxv_romdisk_init(&m->romdisk, m->cpu.flash + 0x400000u, RV_FLASH_SIZE - 0x400000u);
    fs->drv[D_ROM] = m->romdisk.p ? &m->romdisk.ops : NULL;
    fs->drv[D_EXT] = NULL;
}

int zxv_fs_call(struct zxv_machine *m, unsigned n)
{
    zxv_fs *fs = &m->fs;
    rv_cpu *c = &m->cpu;
    uint32_t a0 = c->x[10], a1 = c->x[11], a2 = c->x[12];
    char path[ZXV_FS_PATH], path2[ZXV_FS_PATH];
    int r, s, drive, drive2;
    uint32_t size, attr;
    const zxv_fsops *D;

    attach_drives(m);
    switch (n) {
    case 0:                                             /* fs_open */
        return f_open(m);
    case 1: case 2: {                                   /* fs_read, fs_write */
        if ((s = file_slot(fs, a0, &drive)) < 0) return s;
        D = fs->drv[drive];
        if (!D) return ZXV_E_BADF;
        if (!(fs->f[drive][s].mode & (n == 1 ? ZXV_FO_READ : ZXV_FO_WRITE))) return ZXV_E_ACCESS;
        if (n == 1) {
            uint8_t *p = ram_buf(m, a1, a2);
            if (!p) return ZXV_E_FAULT;
            r = D->read(D->user, fs->f[drive][s].h, p, a2);
            if (r > 0 && m->host.inval) m->host.inval(c, a1, (uint32_t)r);
            return r;
        } else {
            const uint8_t *p = src_buf(m, a1, a2);
            if (!p) return ZXV_E_FAULT;
            return D->write(D->user, fs->f[drive][s].h, p, a2);
        }
    }
    case 3:                                             /* fs_close */
        if ((s = file_slot(fs, a0, &drive)) < 0) return s;
        D = fs->drv[drive];
        r = D ? D->close(D->user, fs->f[drive][s].h) : 0;
        fs->f[drive][s].used = 0;
        return r < 0 ? r : 0;
    case 4:                                             /* fs_seek */
        if ((s = file_slot(fs, a0, &drive)) < 0) return s;
        if (!(D = fs->drv[drive])) return ZXV_E_BADF;
        if (a2 > 2) return ZXV_E_INVAL;
        return D->seek(D->user, fs->f[drive][s].h, (int32_t)a1, (int)a2);
    case 5: {                                           /* fs_stat */
        uint8_t *e = ram_buf(m, a1, 72);
        const char *last;
        if (!e) return ZXV_E_FAULT;
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        D = fs->drv[drive];
        if ((r = D->stat(D->user, path, &size, &attr)) < 0) return r;
        canon(D, path);
        for (last = path + strlen(path); last > path && last[-1] != '/'; last--) {}
        put_dirent(e, last, (attr & 1) ? 0 : size, attr & 1);
        return 0;
    }
    case 6:                                             /* fs_remove */
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        D = fs->drv[drive];
        if ((r = D->stat(D->user, path, &size, &attr)) < 0) return r;
        if (drive == D_ROM) return ZXV_E_ACCESS;
        if (!strcmp(path, "/") || is_open(fs, drive, path)) return ZXV_E_ACCESS;
        if ((attr & 1) && fs->cwd_drive == drive && !casecmp(fs->cwd, path)) return ZXV_E_ACCESS;
        return D->remove(D->user, path);
    case 7:                                             /* fs_rename */
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        {
            char name[ZXV_FS_PATH];
            if ((r = guest_str(m, a1, name)) < 0) return r;
            if ((r = resolve(fs, name, &drive2, path2)) < 0) return r;
        }
        D = fs->drv[drive];
        if (drive2 == D_EXT && !fs->drv[D_EXT]) return ZXV_E_OFFLINE;
        if (drive2 != drive || drive == D_ROM) return ZXV_E_ACCESS;
        if (!strcmp(path, "/") || !strcmp(path2, "/") || is_open(fs, drive, path)) return ZXV_E_ACCESS;
        if ((r = D->stat(D->user, path, &size, &attr)) < 0) return r;
        if (casecmp(path, path2) && D->stat(D->user, path2, &size, &attr) == 0) return ZXV_E_EXIST;
        return D->rename(D->user, path, path2);
    case 8:                                             /* fs_mkdir */
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        D = fs->drv[drive];
        if (D->stat(D->user, path, &size, &attr) == 0) return ZXV_E_EXIST;
        if (drive == D_ROM) return ZXV_E_ACCESS;
        return D->mkdir(D->user, path);
    case 9: {                                           /* fs_chdir */
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        D = fs->drv[drive];
        if (strcmp(path, "/")) {
            if ((r = D->stat(D->user, path, &size, &attr)) < 0) return r;
            if (!(attr & 1)) return ZXV_E_NOTDIR;
        }
        canon(D, path);
        fs->cwd_drive = drive;
        strcpy(fs->cwd, path);
        return 0;
    }
    case 10: {                                          /* fs_getcwd */
        static const char *pfx[3] = { "", "ROM:", "EXT:" };
        unsigned len;
        uint8_t *p;
        strcpy(path, pfx[fs->cwd_drive]);
        strcat(path, fs->cwd);
        len = (unsigned)strlen(path);
        if (len + 1 > a1) return ZXV_E_RANGE;
        if (!(p = ram_buf(m, a0, len + 1))) return ZXV_E_FAULT;
        memcpy(p, path, len + 1);
        return (int)len;
    }
    case 11: {                                          /* fs_opendir */
        listctx l;
        unsigned i;
        if ((r = arg_path(m, 10, path, &drive)) < 0) return r;
        D = fs->drv[drive];
        if (strcmp(path, "/")) {
            if ((r = D->stat(D->user, path, &size, &attr)) < 0) return r;
            if (!(attr & 1)) return ZXV_E_NOTDIR;
        }
        for (i = 0; i < ZXV_FS_DIRS && fs->d[drive][i].used; i++) {}
        if (i == ZXV_FS_DIRS) return ZXV_E_MFILE;
        memset(&l, 0, sizeof l);
        if ((r = D->list(D->user, path, list_cb, &l)) < 0) return r;
        l.max = l.n;
        l.n = 0;
        if (l.max) {
            l.e = (zxv_fs_entry *)rv_host_alloc(l.max * sizeof(zxv_fs_entry));
            if (!l.e) return ZXV_E_IO;
            if ((r = D->list(D->user, path, list_cb, &l)) < 0) { rv_host_free(l.e); return r; }
            if (l.n > l.max) l.n = l.max;
            sort_entries(l.e, l.n);
        }
        fs->d[drive][i].e = l.e;
        fs->d[drive][i].n = l.n;
        fs->d[drive][i].pos = 0;
        fs->d[drive][i].used = 1;
        return drive * 4 + (int)i;
    }
    case 12: {                                          /* fs_readdir */
        uint8_t *e;
        if ((s = dir_slot(fs, a0, &drive)) < 0) return s;
        if (!(e = ram_buf(m, a1, 72))) return ZXV_E_FAULT;
        if (fs->d[drive][s].pos >= fs->d[drive][s].n) return 0;
        {
            zxv_fs_entry *x = &fs->d[drive][s].e[fs->d[drive][s].pos++];
            put_dirent(e, x->name, (x->attr & 1) ? 0 : x->size, x->attr & 1);
        }
        return 1;
    }
    case 13:                                            /* fs_closedir */
        if ((s = dir_slot(fs, a0, &drive)) < 0) return s;
        if (fs->d[drive][s].e) rv_host_free(fs->d[drive][s].e);
        memset(&fs->d[drive][s], 0, sizeof fs->d[drive][s]);
        return 0;
    }
    return ZXV_E_ACCESS;
}

void zxv_fs_reset(struct zxv_machine *m)
{
    zxv_fs *fs = &m->fs;
    unsigned i, k;
    for (k = 0; k < ZXV_FS_DRIVES; k++) {
        const zxv_fsops *D = fs->drv[k];
        for (i = 0; i < ZXV_FS_FILES; i++)
            if (fs->f[k][i].used && D) D->close(D->user, fs->f[k][i].h);
        for (i = 0; i < ZXV_FS_DIRS; i++)
            if (fs->d[k][i].e) rv_host_free(fs->d[k][i].e);
    }
    memset(fs->f, 0, sizeof fs->f);
    memset(fs->d, 0, sizeof fs->d);
    memset(fs->drv, 0, sizeof fs->drv);
    m->romdisk.p = 0;                                   /* se vuelve a buscar en la flash */
    fs->cwd_drive = D_SD;
    strcpy(fs->cwd, "/");
}
