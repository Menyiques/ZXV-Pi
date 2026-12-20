#!/bin/sh
# Compila el arnés de PC -> pc/zxv_pc.exe
set -e
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
S=../third_party/zxv_sdk/sound
gcc -O2 -Wall -Wno-unused-function -o zxv_pc.exe zxv_pc.c fs_win.c ../core/zxv_machine.c ../core/zxv_fs.c ../core/zxv_romdisk.c ../core/rv32.c \
  $S/sndsynth.c $S/aysynth.c $S/smpsynth.c -lgdi32 -lwinmm
echo ok
