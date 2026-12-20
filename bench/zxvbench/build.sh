#!/bin/sh
# Compila zxvbench.zxv con el SDK de ZX-V (third_party/zxv_sdk, MIT)
set -e
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
SDK=../../third_party/zxv_sdk
MARCH=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp
mkdir -p out
riscv64-unknown-elf-gcc -O2 -march=$MARCH -mabi=ilp32 -ffreestanding -fno-builtin -Wall \
  -nostdlib -nostartfiles -I$SDK/include -T $SDK/zxv.ld -Wl,--gc-sections \
  $SDK/crt0.S zxvbench.c -lgcc -o out/zxvbench.elf
riscv64-unknown-elf-objcopy -O binary -j .text -j .rodata -j .data -j .tdata out/zxvbench.elf out/zxvbench.bin
riscv64-unknown-elf-size out/zxvbench.elf
python ../../tools/mkzxv.py out/zxvbench.elf out/zxvbench.bin out/zxvbench.zxv ZXVBENCH 1
