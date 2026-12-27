//
// fs_fatfs.cpp -- la tarjeta de la máquina en la Pi: la carpeta zxv/ de la
// propia tarjeta SD (FAT32), con FatFs. Así los ficheros de arranque no se ven.
//
#include <fatfs/ff.h>
#include <circle/util.h>
#include <circle/new.h>
#include "fs_fatfs.h"

static char s_Root[32];

static void HostPath (const char *p, char *out)
{
	strcpy (out, s_Root);
	if (strcmp (p, "/") != 0) strcat (out, p);
}

static int NotDir (const char *p)
{
	char tmp[300], hp[300];
	const char *s = p + 1;
	while ((s = strchr (s, '/')) != 0)
	{
		FILINFO fi;
		memcpy (tmp, p, s - p);
		tmp[s - p] = 0;
		HostPath (tmp, hp);
		if (f_stat (hp, &fi) == FR_OK && !(fi.fattrib & AM_DIR)) return 1;
		s++;
	}
	return 0;
}

static int Err (FRESULT r, const char *p)
{
	switch (r)
	{
	case FR_OK:			return 0;
	case FR_NO_FILE:
	case FR_NO_PATH:		return p && NotDir (p) ? ZXV_E_NOTDIR : ZXV_E_NOENT;
	case FR_INVALID_NAME:		return ZXV_E_NAME;
	case FR_DENIED:
	case FR_WRITE_PROTECTED:
	case FR_LOCKED:			return ZXV_E_ACCESS;
	case FR_EXIST:			return ZXV_E_EXIST;
	case FR_TOO_MANY_OPEN_FILES:	return ZXV_E_MFILE;
	case FR_NOT_READY:
	case FR_NOT_ENABLED:
	case FR_NO_FILESYSTEM:		return ZXV_E_NOCARD;
	default:			return ZXV_E_IO;
	}
}

// Los ficheros abiertos, para cerrarlos todos al apagar
#define MAX_OPEN 32
static FIL *s_pOpen[MAX_OPEN];

static void Track (FIL *f, FIL *nw)
{
	for (unsigned i = 0; i < MAX_OPEN; i++)
		if (s_pOpen[i] == f) { s_pOpen[i] = nw; return; }
}

static int Open (void *u, const char *p, unsigned mode, void **h)
{
	char hp[300];
	HostPath (p, hp);
	BYTE m = 0;
	if (mode & ZXV_FO_READ) m |= FA_READ;
	if (mode & ZXV_FO_WRITE) m |= FA_WRITE;
	if (mode & ZXV_FO_CREATE) m |= (mode & ZXV_FO_TRUNC) ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS;
	else m |= FA_OPEN_EXISTING;
	FIL *f = new FIL;
	if (!f) return ZXV_E_IO;
	FRESULT r = f_open (f, hp, m);
	if (r != FR_OK) { delete f; return Err (r, p); }
	if ((mode & ZXV_FO_TRUNC) && !(mode & ZXV_FO_CREATE)) f_truncate (f);
	if (mode & ZXV_FO_APPEND) f_lseek (f, f_size (f));
	Track (0, f);
	*h = f;
	return 0;
}

static int Read (void *u, void *h, void *buf, uint32_t n)
{
	UINT got;
	FRESULT r = f_read ((FIL *) h, buf, n, &got);
	return r != FR_OK ? Err (r, 0) : (int) got;
}

static int Write (void *u, void *h, const void *buf, uint32_t n)
{
	UINT put;
	FRESULT r = f_write ((FIL *) h, buf, n, &put);
	if (r != FR_OK) return Err (r, 0);
	if (put == 0 && n) return ZXV_E_NOSPC;
	return (int) put;
}

static int Seek (void *u, void *h, int32_t off, int whence)
{
	FIL *f = (FIL *) h;
	int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t) f_tell (f) : (int64_t) f_size (f);
	int64_t np = base + off;
	if (np < 0 || np > 0x7FFFFFFF) return ZXV_E_INVAL;
	FRESULT r = f_lseek (f, (FSIZE_t) np);
	return r != FR_OK ? Err (r, 0) : (int) f_tell (f);
}

static int Close (void *u, void *h)
{
	FRESULT r = f_close ((FIL *) h);
	Track ((FIL *) h, 0);
	delete (FIL *) h;
	return Err (r, 0);
}

static int Stat (void *u, const char *p, uint32_t *size, uint32_t *attr)
{
	if (strcmp (p, "/") == 0) { *size = 0; *attr = 1; return 0; }
	char hp[300];
	HostPath (p, hp);
	FILINFO fi;
	FRESULT r = f_stat (hp, &fi);
	if (r != FR_OK) return Err (r, p);
	*size = (uint32_t) fi.fsize;
	*attr = (fi.fattrib & AM_DIR) ? 1 : 0;
	return 0;
}

static int List (void *u, const char *p, zxv_fs_listcb cb, void *ctx)
{
	char hp[300];
	HostPath (p, hp);
	DIR d;
	FILINFO fi;
	FRESULT r = f_opendir (&d, hp);
	if (r != FR_OK) return Err (r, p);
	while ((r = f_readdir (&d, &fi)) == FR_OK && fi.fname[0])
	{
		if (fi.fattrib & (AM_HID | AM_SYS)) continue;
		cb (ctx, fi.fname, (uint32_t) fi.fsize, (fi.fattrib & AM_DIR) ? 1 : 0);
	}
	f_closedir (&d);
	return r == FR_OK ? 0 : Err (r, p);
}

static int CountCb (void *ctx, const char *name, uint32_t size, uint32_t attr)
{
	(*(unsigned *) ctx)++;
	return 0;
}

static int Remove (void *u, const char *p)
{
	uint32_t size, attr;
	int r = Stat (u, p, &size, &attr);
	if (r < 0) return r;
	if (attr & 1)
	{
		unsigned n = 0;
		char hp[300];
		HostPath (p, hp);
		DIR d;
		FILINFO fi;
		if (f_opendir (&d, hp) == FR_OK)        // también los ocultos cuentan
		{
			while (f_readdir (&d, &fi) == FR_OK && fi.fname[0]) n++;
			f_closedir (&d);
		}
		if (n) return ZXV_E_NOTEMPTY;
	}
	char hp[300];
	HostPath (p, hp);
	return Err (f_unlink (hp), p);
}

static int Rename (void *u, const char *from, const char *to)
{
	char a[300], b[300];
	HostPath (from, a);
	HostPath (to, b);
	return Err (f_rename (a, b), to);
}

static int MkDir (void *u, const char *p)
{
	char hp[300];
	HostPath (p, hp);
	return Err (f_mkdir (hp), p);
}

static const zxv_fsops s_Ops = { Open, Read, Write, Seek, Close, Stat, Remove, Rename, MkDir, List, 0 };

void fs_fatfs_close_all (void)
{
	for (unsigned i = 0; i < MAX_OPEN; i++)
		if (s_pOpen[i])
		{
			f_close (s_pOpen[i]);
			s_pOpen[i] = 0;         // el FIL se queda: la máquina ya no sigue
		}
}

const zxv_fsops *fs_fatfs_init (const char *pRoot)
{
	strcpy (s_Root, pRoot);
	FILINFO fi;
	if (f_stat (s_Root, &fi) != FR_OK)
	{
		if (f_mkdir (s_Root) != FR_OK) return 0;
	}
	else if (!(fi.fattrib & AM_DIR)) return 0;
	(void) CountCb;
	return &s_Ops;
}
