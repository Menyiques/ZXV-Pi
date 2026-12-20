/* zxv_romdisk.c -- ver zxv_romdisk.h */
#include "zxv_romdisk.h"
#include <string.h>

void *rv_host_alloc(size_t n);
void  rv_host_free(void *p);

#define REC(rd, i) ((rd)->p + 0x10u + (uint32_t)(i) * 80u)

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* Una entrada sana: los hijos y los datos caen dentro del disco. */
static int rec_ok(const zxv_romdisk *rd, uint32_t i)
{
    const uint8_t *r = REC(rd, i);
    uint32_t a = rd32(r + 64), b = rd32(r + 68), c = rd32(r + 72), d = rd32(r + 76);
    if (i >= rd->n) return 0;
    if (a & 1) return c <= rd->n && d <= rd->n - c;
    return c <= rd->size && b <= rd->size - c;
}

/* "/a/b" -> índice de la entrada, o ZXV_E_*. */
static int lookup(const zxv_romdisk *rd, const char *path)
{
    uint32_t cur = 0;
    const char *s = path;
    while (*s == '/') s++;
    while (*s) {
        const char *e = s;
        uint32_t k, first, cnt, n;
        const uint8_t *r = REC(rd, cur);
        while (*e && *e != '/') e++;
        n = (uint32_t)(e - s);
        if (!(rd32(r + 64) & 1)) return ZXV_E_NOTDIR;
        first = rd32(r + 72);
        cnt = rd32(r + 76);
        for (k = 0; k < cnt; k++) {
            const char *nm = (const char *)REC(rd, first + k);
            uint32_t j;
            for (j = 0; j < n && j < 64 && lower((unsigned char)nm[j]) == lower((unsigned char)s[j]); j++) {}
            if (j == n && (n == 64 || !nm[n])) break;
        }
        if (k == cnt) return ZXV_E_NOENT;
        cur = first + k;
        if (!rec_ok(rd, cur)) return ZXV_E_IO;
        s = e;
        while (*s == '/') s++;
    }
    return (int)cur;
}

typedef struct { uint32_t off, size, pos; } rfile;

static int r_open(void *u, const char *path, unsigned mode, void **h)
{
    zxv_romdisk *rd = (zxv_romdisk *)u;
    int i = lookup(rd, path);
    rfile *f;
    if (i < 0) return i;
    if (mode & ~ZXV_FO_READ) return ZXV_E_ACCESS;
    if (rd32(REC(rd, i) + 64) & 1) return ZXV_E_ISDIR;
    if (!(f = (rfile *)rv_host_alloc(sizeof *f))) return ZXV_E_IO;
    f->off = rd32(REC(rd, i) + 72);
    f->size = rd32(REC(rd, i) + 68);
    f->pos = 0;
    *h = f;
    return 0;
}

static int r_read(void *u, void *h, void *buf, uint32_t n)
{
    zxv_romdisk *rd = (zxv_romdisk *)u;
    rfile *f = (rfile *)h;
    if (f->pos >= f->size) return 0;
    if (n > f->size - f->pos) n = f->size - f->pos;
    if (n > 0x7FFFFFFFu) n = 0x7FFFFFFFu;
    memcpy(buf, rd->p + f->off + f->pos, n);
    f->pos += n;
    return (int)n;
}

static int r_write(void *u, void *h, const void *buf, uint32_t n)
{
    (void)u; (void)h; (void)buf; (void)n;
    return ZXV_E_ACCESS;
}

static int r_seek(void *u, void *h, int32_t off, int whence)
{
    rfile *f = (rfile *)h;
    int64_t p = whence == 0 ? off : whence == 1 ? (int64_t)f->pos + off : (int64_t)f->size + off;
    (void)u;
    if (p < 0 || p > 0x7FFFFFFF) return ZXV_E_INVAL;
    f->pos = (uint32_t)p;
    return (int)p;
}

static int r_close(void *u, void *h)
{
    (void)u;
    rv_host_free(h);
    return 0;
}

static int r_stat(void *u, const char *path, uint32_t *size, uint32_t *attr)
{
    zxv_romdisk *rd = (zxv_romdisk *)u;
    int i = lookup(rd, path);
    if (i < 0) return i;
    *attr = rd32(REC(rd, i) + 64) & 1;
    *size = *attr ? 0 : rd32(REC(rd, i) + 68);
    return 0;
}

static int r_ro(void *u, const char *path)
{
    (void)u; (void)path;
    return ZXV_E_ACCESS;
}

static int r_rename(void *u, const char *a, const char *b)
{
    (void)u; (void)a; (void)b;
    return ZXV_E_ACCESS;
}

static int r_list(void *u, const char *path, zxv_fs_listcb cb, void *ctx)
{
    zxv_romdisk *rd = (zxv_romdisk *)u;
    int i = lookup(rd, path);
    uint32_t k, first, cnt;
    if (i < 0) return i;
    if (!(rd32(REC(rd, i) + 64) & 1)) return ZXV_E_NOTDIR;
    first = rd32(REC(rd, i) + 72);
    cnt = rd32(REC(rd, i) + 76);
    for (k = 0; k < cnt; k++) {
        const uint8_t *r = REC(rd, first + k);
        char name[64];
        uint32_t a;
        if (!rec_ok(rd, first + k)) return ZXV_E_IO;
        memcpy(name, r, 63);
        name[63] = 0;
        a = rd32(r + 64) & 1;
        cb(ctx, name, a ? 0 : rd32(r + 68), a);
    }
    return 0;
}

int zxv_romdisk_init(zxv_romdisk *rd, const uint8_t *p, uint32_t avail)
{
    uint32_t size, n;
    memset(rd, 0, sizeof *rd);
    if (avail < 0x60 || memcmp(p, "ZXVROMD1", 8)) return -1;
    size = rd32(p + 8);
    n = rd32(p + 12);
    if (size > avail || size < 0x10 || n == 0 || n > (size - 0x10) / 80) return -1;
    rd->p = p;
    rd->size = size;
    rd->n = n;
    if (!rec_ok(rd, 0) || !(rd32(REC(rd, 0) + 64) & 1)) { rd->p = 0; return -1; }
    rd->ops.open = r_open;
    rd->ops.read = r_read;
    rd->ops.write = r_write;
    rd->ops.seek = r_seek;
    rd->ops.close = r_close;
    rd->ops.stat = r_stat;
    rd->ops.remove = r_ro;
    rd->ops.rename = r_rename;
    rd->ops.mkdir = r_ro;
    rd->ops.list = r_list;
    rd->ops.user = rd;
    return 0;
}
