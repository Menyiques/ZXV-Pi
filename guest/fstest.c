/*
 * fstest.c -- prueba de los ficheros de la máquina (spec §7.7) por la
 * interfaz con la plataforma (0x2000_1240), sin la ROM. Escribe un informe
 * por el servicio 1 y sale con el número de fallos (servicio 0).
 * Necesita una tarjeta vacía.
 */
#include <stdint.h>

#define PIF(n) (*(void **)(0x20001240u + 4 * (n)))
typedef struct { char name[64]; uint32_t size, attr; } dirent;

#define fs_open(n, m)     ((int (*)(const char *, uint32_t))PIF(3))(n, m)
#define fs_read(f, b, n)  ((int (*)(int, void *, uint32_t))PIF(4))(f, b, n)
#define fs_write(f, b, n) ((int (*)(int, const void *, uint32_t))PIF(5))(f, b, n)
#define fs_close(f)       ((int (*)(int))PIF(6))(f)
#define fs_seek(f, o, w)  ((int (*)(int, int32_t, int))PIF(7))(f, o, w)
#define fs_stat(n, e)     ((int (*)(const char *, dirent *))PIF(8))(n, e)
#define fs_remove(n)      ((int (*)(const char *))PIF(9))(n)
#define fs_rename(a, b)   ((int (*)(const char *, const char *))PIF(10))(a, b)
#define fs_mkdir(n)       ((int (*)(const char *))PIF(11))(n)
#define fs_chdir(n)       ((int (*)(const char *))PIF(12))(n)
#define fs_getcwd(b, n)   ((int (*)(char *, uint32_t))PIF(13))(b, n)
#define fs_opendir(n)     ((int (*)(const char *))PIF(14))(n)
#define fs_readdir(d, e)  ((int (*)(int, dirent *))PIF(15))(d, e)
#define fs_closedir(d)    ((int (*)(int))PIF(16))(d)

enum { R = 1, W = 2, C = 4, T = 8, A = 16 };

static void putc_(int c) { register int a0 __asm__("a0") = c; __asm__ volatile(".insn i 0x0b, 0, a0, a0, 1" : "+r"(a0)); }
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putn(int v)
{
    char b[12]; int i = 0; unsigned u = v < 0 ? -(unsigned)v : (unsigned)v;
    if (v < 0) putc_('-');
    do b[i++] = (char)('0' + u % 10); while (u /= 10);
    while (i) putc_(b[--i]);
}
static int streq(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }

static int fails, tests;
static void check(const char *what, int got, int want)
{
    tests++;
    if (got != want) { fails++; puts_("FALLO "); }
    else puts_("ok    ");
    puts_(what); puts_(" = "); putn(got);
    if (got != want) { puts_(" (esperado "); putn(want); putc_(')'); }
    putc_('\n');
}
static void check_s(const char *what, const char *got, const char *want)
{
    tests++;
    if (!streq(got, want)) { fails++; puts_("FALLO "); } else puts_("ok    ");
    puts_(what); puts_(" = \""); puts_(got); puts_("\"\n");
}

static char buf[256];
static uint32_t code[4] __attribute__((aligned(4)));

int main(void)
{
    dirent e;
    int f, g, d, i, n;
    static const char *names[8] = { "f0", "f1", "f2", "f3", "f4", "f5", "f6", "f7" };

    check("getcwd", fs_getcwd(buf, sizeof buf), 1);
    check_s("cwd", buf, "/");
    check("mkdir prueba", fs_mkdir("prueba"), 0);
    check("mkdir otra vez", fs_mkdir("Prueba"), -2);
    check("chdir PRUEBA", fs_chdir("PRUEBA"), 0);
    fs_getcwd(buf, sizeof buf);
    check_s("cwd", buf, "/prueba");
    check("getcwd sin sitio", fs_getcwd(buf, 3), -15);

    f = fs_open("hola.txt", W | C | T);
    check("open crear", f, 0);
    check("write", fs_write(f, "hola, mundo", 11), 11);
    check("open escribir abierto", fs_open("HOLA.TXT", W), -9);
    g = fs_open("hola.txt", R);
    check("open leer abierto", g, 1);
    check("close", fs_close(f), 0);
    check("close", fs_close(g), 0);
    check("close otra vez", fs_close(g), -7);

    f = fs_open("Hola.Txt", R);
    n = fs_read(f, buf, 100);
    check("read", n, 11);
    buf[n] = 0;
    check_s("contenido", buf, "hola, mundo");
    check("seek fin", fs_seek(f, 0, 2), 11);
    check("seek -5", fs_seek(f, -5, 1), 6);
    n = fs_read(f, buf, 100); buf[n] = 0;
    check_s("desde 6", buf, "mundo");
    check("write en lectura", fs_write(f, "x", 1), -9);
    check("read fuera de la RAM", fs_read(f, (void *)0x10040000, 4), -10);
    fs_close(f);
    f = fs_open("hola.txt", W | A);
    check("write desde la flash", fs_write(f, (void *)0x30000000, 4), -10);
    fs_write(f, "!", 1);
    fs_close(f);
    check("stat", fs_stat("hola.txt", &e), 0);
    check_s("stat nombre", e.name, "hola.txt");
    check("stat tamaño (append)", (int)e.size, 12);
    check("stat attr", (int)e.attr, 0);
    check("stat carpeta", fs_stat("/prueba", &e), 0);
    check("stat carpeta attr", (int)e.attr, 1);

    check("open no existe", fs_open("nada.txt", R), -1);
    check("open carpeta", fs_open("..", R), -5);
    check("open nombre malo", fs_open("a*b", R), -3);
    check("open acaba en punto", fs_open("abc.", R), -3);
    check("open sin modo", fs_open("x", 0), -9);
    check("open crear sin escribir", fs_open("x", R | C), -9);
    check("open ruta por fichero", fs_open("hola.txt/x", R), -4);
    check("read descriptor malo", fs_read(5, buf, 1), -7);

    for (i = 0; i < 8; i++) check("open f", fs_open(names[i], W | C), i);
    check("open noveno", fs_open("f8", W | C), -8);
    for (i = 0; i < 8; i++) fs_close(i);

    check("mkdir Sub", fs_mkdir("Sub"), 0);
    d = fs_opendir("");
    check("opendir", d, 0);
    buf[0] = 0;
    {
        char *p = buf;
        while (fs_readdir(d, &e) == 1) {
            const char *s = e.name;
            while (*s) *p++ = *s++;
            if (e.attr & 1) *p++ = '/';
            *p++ = ' ';
        }
        *p = 0;
    }
    check_s("listado", buf, "f0 f1 f2 f3 f4 f5 f6 f7 hola.txt Sub/ ");
    check("closedir", fs_closedir(d), 0);
    check("opendir fichero", fs_opendir("hola.txt"), -4);

    check("rename", fs_rename("hola.txt", "adios.txt"), 0);
    check("rename a existente", fs_rename("f0", "F1"), -2);
    check("rename mayúsculas", fs_rename("f0", "F0"), 0);
    check("remove Sub", fs_remove("sub"), 0);
    check("remove carpeta actual", fs_remove("/prueba"), -9);
    check("chdir ..", fs_chdir(".."), 0);
    check("chdir .. en la raíz", fs_chdir("../.."), 0);
    fs_getcwd(buf, sizeof buf);
    check_s("cwd", buf, "/");
    check("remove no vacía", fs_remove("prueba"), -6);
    check("chdir ROM:", fs_chdir("ROM:"), -1);
    check("open EXT:", fs_open("EXT:x", R), -18);
    check("stat SD:", fs_stat("SD:prueba/adios.txt", &e), 0);

    /* Código cargado de un fichero: li a0,42; ret  y luego  li a0,7; ret */
    {
        static const uint32_t c42[2] = { 0x02a00513u, 0x00008067u }, c7[2] = { 0x00700513u, 0x00008067u };
        int (*fn)(void) = (int (*)(void))code;
        f = fs_open("code.bin", W | C | T); fs_write(f, c42, 8); fs_close(f);
        f = fs_open("code.bin", R); fs_read(f, code, 8); fs_close(f);
        __asm__ volatile("fence.i" ::: "memory");
        check("código 1", fn(), 42);
        f = fs_open("code.bin", W | T); fs_write(f, c7, 8); fs_close(f);
        f = fs_open("code.bin", R); fs_read(f, code, 8); fs_close(f);
        __asm__ volatile("fence.i" ::: "memory");
        check("código 2", fn(), 7);
        check("remove code.bin", fs_remove("code.bin"), 0);
    }

    /* Limpieza */
    {
        static char pth[] = "/prueba/f0";
        for (i = 0; i < 8; i++) { pth[9] = (char)('0' + i); check("remove f", fs_remove(pth), 0); }
    }
    check("remove adios", fs_remove("prueba/adios.txt"), 0);
    check("remove prueba", fs_remove("prueba"), 0);

    puts_("\n"); putn(tests); puts_(" pruebas, "); putn(fails); puts_(" fallos\n");
    return fails;
}
