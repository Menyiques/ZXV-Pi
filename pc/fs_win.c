/* fs_win.c -- la tarjeta de la máquina sobre una carpeta de Windows. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "fs_win.h"

static char root[MAX_PATH];

static void host_path(const char *p, char *out)
{
    char *q;
    snprintf(out, MAX_PATH * 2, "%s%s", root, strcmp(p, "/") ? p : "");
    for (q = out; *q; q++) if (*q == '/') *q = '\\';
}

/* ¿Alguna parte de la ruta (sin la última) es un fichero? */
static int notdir(const char *p)
{
    char tmp[300], hp[MAX_PATH * 2];
    const char *s = p + 1;
    while ((s = strchr(s, '/'))) {
        DWORD a;
        memcpy(tmp, p, (size_t)(s - p));
        tmp[s - p] = 0;
        host_path(tmp, hp);
        a = GetFileAttributesA(hp);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return 1;
        s++;
    }
    return 0;
}

static int err(const char *p)
{
    DWORD e = GetLastError();
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_DIRECTORY:
        return p && notdir(p) ? ZXV_E_NOTDIR : ZXV_E_NOENT;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_WRITE_PROTECT: return ZXV_E_ACCESS;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return ZXV_E_EXIST;
    case ERROR_DIR_NOT_EMPTY: return ZXV_E_NOTEMPTY;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: return ZXV_E_NOSPC;
    case ERROR_NEGATIVE_SEEK: return ZXV_E_INVAL;
    default: return ZXV_E_IO;
    }
}

static int w_open(void *u, const char *p, unsigned mode, void **h)
{
    char hp[MAX_PATH * 2];
    DWORD acc = 0, disp;
    HANDLE f;
    (void)u;
    host_path(p, hp);
    if (mode & ZXV_FO_READ) acc |= GENERIC_READ;
    if (mode & ZXV_FO_WRITE) acc |= GENERIC_WRITE;
    if (mode & ZXV_FO_CREATE) disp = (mode & ZXV_FO_TRUNC) ? CREATE_ALWAYS : OPEN_ALWAYS;
    else disp = (mode & ZXV_FO_TRUNC) ? TRUNCATE_EXISTING : OPEN_EXISTING;
    f = CreateFileA(hp, acc, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, disp,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return err(p);
    if (mode & ZXV_FO_APPEND) SetFilePointer(f, 0, NULL, FILE_END);
    *h = f;
    return 0;
}

static int w_read(void *u, void *h, void *buf, uint32_t n)
{
    DWORD got;
    (void)u;
    if (!ReadFile((HANDLE)h, buf, n, &got, NULL)) return err(NULL);
    return (int)got;
}

static int w_write(void *u, void *h, const void *buf, uint32_t n)
{
    DWORD put;
    (void)u;
    if (!WriteFile((HANDLE)h, buf, n, &put, NULL)) return err(NULL);
    return (int)put;
}

static int w_seek(void *u, void *h, int32_t off, int whence)
{
    LARGE_INTEGER d, np;
    (void)u;
    d.QuadPart = off;
    if (!SetFilePointerEx((HANDLE)h, d, &np, whence == 0 ? FILE_BEGIN : whence == 1 ? FILE_CURRENT : FILE_END))
        return err(NULL);
    if (np.QuadPart > 0x7FFFFFFF) return ZXV_E_INVAL;
    return (int)np.QuadPart;
}

static int w_close(void *u, void *h)
{
    (void)u;
    return CloseHandle((HANDLE)h) ? 0 : ZXV_E_IO;
}

static int w_stat(void *u, const char *p, uint32_t *size, uint32_t *attr)
{
    char hp[MAX_PATH * 2];
    WIN32_FILE_ATTRIBUTE_DATA d;
    (void)u;
    if (!strcmp(p, "/")) { *size = 0; *attr = 1; return 0; }
    host_path(p, hp);
    if (!GetFileAttributesExA(hp, GetFileExInfoStandard, &d)) return err(p);
    *attr = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
    *size = d.nFileSizeHigh ? 0xFFFFFFFFu : d.nFileSizeLow;
    return 0;
}

static int w_remove(void *u, const char *p)
{
    char hp[MAX_PATH * 2];
    DWORD a;
    (void)u;
    host_path(p, hp);
    a = GetFileAttributesA(hp);
    if (a == INVALID_FILE_ATTRIBUTES) return err(p);
    if (a & FILE_ATTRIBUTE_DIRECTORY) return RemoveDirectoryA(hp) ? 0 : err(p);
    return DeleteFileA(hp) ? 0 : err(p);
}

static int w_rename(void *u, const char *from, const char *to)
{
    char a[MAX_PATH * 2], b[MAX_PATH * 2];
    (void)u;
    host_path(from, a);
    host_path(to, b);
    return MoveFileExA(a, b, 0) ? 0 : err(to);
}

static int w_mkdir(void *u, const char *p)
{
    char hp[MAX_PATH * 2];
    (void)u;
    host_path(p, hp);
    return CreateDirectoryA(hp, NULL) ? 0 : err(p);
}

static int w_list(void *u, const char *p, zxv_fs_listcb cb, void *ctx)
{
    char hp[MAX_PATH * 2];
    WIN32_FIND_DATAA fd;
    HANDLE f;
    (void)u;
    host_path(p, hp);
    strcat(hp, "\\*");
    f = FindFirstFileA(hp, &fd);
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND ? 0 : err(p);
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        cb(ctx, fd.cFileName, fd.nFileSizeHigh ? 0xFFFFFFFFu : fd.nFileSizeLow,
           (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return 0;
}

static const zxv_fsops ops = { w_open, w_read, w_write, w_seek, w_close, w_stat, w_remove,
                               w_rename, w_mkdir, w_list, NULL };

const zxv_fsops *fs_win_init(const char *folder)
{
    DWORD a;
    if (!GetFullPathNameA(folder, sizeof root, root, NULL)) return NULL;
    a = GetFileAttributesA(root);
    if (a == INVALID_FILE_ATTRIBUTES && !CreateDirectoryA(root, NULL)) return NULL;
    if (strlen(root) && root[strlen(root) - 1] == '\\') root[strlen(root) - 1] = 0;
    return &ops;
}
