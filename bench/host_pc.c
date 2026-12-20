/* Arnés de PC: ejecuta un binario plano RV32 (CoreMark) en el intérprete
   y mide MIPS.  Uso: host_pc programa.bin */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "../core/rv32.h"

void *rv_host_alloc(size_t n) { return calloc(1, n); }
void  rv_host_free(void *p) { free(p); }

static LARGE_INTEGER qpf, qp0;
static uint64_t now_us(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)((t.QuadPart - qp0.QuadPart) * 1000000.0 / qpf.QuadPart);
}

static uint64_t mark_i0, mark_t0, mark_i, mark_t;
static int exit_code;

static int svc(rv_cpu *c, int n)
{
    switch (n) {
    case 0: exit_code = (int)c->x[10]; return 1;
    case 1: putchar((int)(c->x[10] & 0xff)); break;
    case 2: c->x[10] = (uint32_t)now_us(); break;
    case 3:
        if (c->x[10]) { mark_i0 = c->instret; mark_t0 = now_us(); }
        else { mark_i = c->instret - mark_i0; mark_t = now_us() - mark_t0; }
        break;
    default: return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    static rv_cpu cpu;
    FILE *f;
    long n;
    int r;
    uint64_t t0;
    if (argc < 2) { fprintf(stderr, "uso: host_pc prog.bin\n"); return 2; }
    QueryPerformanceFrequency(&qpf);
    QueryPerformanceCounter(&qp0);
    if (rv_init(&cpu)) { fprintf(stderr, "sin memoria\n"); return 1; }
    f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    n = (long)fread(cpu.ram + 0x34000, 1, 240 * 1024, f);
    fclose(f);
    printf("cargado %ld bytes en 0x20034000\n", n);
    cpu.custom = svc;
    rv_set_pc(&cpu, 0x20034000u);
    t0 = now_us();
    do r = rv_run(&cpu, 1 << 22); while (r == RV_BUDGET);
    fflush(stdout);
    if (r == RV_FAULT)
        printf("\nFALLO: causa %u tval 0x%08x pc 0x%08x\n", cpu.cause, cpu.tval, rv_get_pc(&cpu));
    printf("\nsalida %d, %llu instr en %.2f s\n", exit_code,
           (unsigned long long)cpu.instret, (now_us() - t0) / 1e6);
    if (mark_t)
        printf("zona medida: %llu instr, %.3f s -> %.1f MIPS\n",
               (unsigned long long)mark_i, mark_t / 1e6, mark_i / (double)mark_t);
    return r == RV_STOPPED ? exit_code : 1;
}
