#!/bin/sh
# Compila los programas de prueba de la máquina -> out/*.bin (cargan en 0x2003_4000)
set -e
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
mkdir -p out
MARCH=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp
for p in demo fstest; do
  riscv64-unknown-elf-gcc -O2 -march=$MARCH -mabi=ilp32 -ffreestanding -Wall \
    -nostdlib -nostartfiles -T ../bench/zxvport/link.ld -Wl,--gc-sections \
    ../bench/zxvport/crt0.S $p.c -lgcc -o out/$p.elf
  riscv64-unknown-elf-objcopy -O binary out/$p.elf out/$p.bin
  riscv64-unknown-elf-size out/$p.elf
done
