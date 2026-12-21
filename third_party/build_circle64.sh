#!/bin/bash
# Circle (https://github.com/rsta2/circle, GPL 3) para ZXV-Pi: Pi 3B en AArch64.
#
# Si no está, lo clona en third_party/circle64 en la versión probada y le pone
# los dos parches de ZXV-Pi (third_party/patches):
#   circle-jit-exec-heap.patch  la RAM normal ejecutable, para el JIT
#   circle-hostap-zxv.patch     funciones zxv_wpa_* para el cuadro Wi-Fi de la ROM
# Luego lo compila con los addons que usa ZXV-Pi (FatFs, SDCard, WLAN): una
# copia para la Pi 3B (circle64, RASPPI=3) y otra para la Pi 4 / 400
# (circle64-rpi4, RASPPI=4; con su armstub8-rpi4.bin en boot/) y otra para
# la Pi 5 / 500 (circle64-rpi5, RASPPI=5).
#
# Necesita la toolchain de Arm aarch64-none-elf (probado con la 15.2):
#   TOOLCHAIN=/ruta/aarch64-15.2/bin bash third_party/build_circle64.sh
set -e
CIRCLE_COMMIT=7a81e1b480fe7d19fc1fc695b89bff0a0848f44b      # Circle 51.1.1
HOSTAP_COMMIT=966cab4a3bc958e7ff304a46d91a6172a1bfecaf      # rsta2/hostap
TOOLCHAIN="${TOOLCHAIN:-/c/CLAUDE/toolchains/aarch64-15.2/bin}"
export PATH="$TOOLCHAIN:/usr/bin:$PATH"
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

if [ ! -d circle64 ]; then
  git clone https://github.com/rsta2/circle.git circle64
  git -C circle64 checkout -q $CIRCLE_COMMIT
  git -C circle64 submodule update --init addon/wlan/hostap
  git -C circle64/addon/wlan/hostap checkout -q $HOSTAP_COMMIT
  git -C circle64 apply "$HERE/patches/circle-jit-exec-heap.patch"
  git -C circle64/addon/wlan/hostap apply -p4 "$HERE/patches/circle-hostap-zxv.patch"
fi

[ -d circle64-rpi4 ] || cp -r circle64 circle64-rpi4
[ -d circle64-rpi5 ] || cp -r circle64 circle64-rpi5

build() {   # build CARPETA RASPPI
  ( cd "$1"
    ./configure -r "$2" -p aarch64-none-elf- -f
    ./makeall clean >/dev/null 2>&1 || true
    for a in addon/fatfs addon/SDCard addon/wlan; do make -C $a clean >/dev/null 2>&1 || true; done
    make -C addon/wlan/hostap/wpa_supplicant -f Makefile.circle clean >/dev/null 2>&1 || true
    ./makeall --nosample -j8
    make -C addon/fatfs
    make -C addon/SDCard
    make -C addon/wlan
    make -C addon/wlan/hostap/wpa_supplicant -f Makefile.circle
    if [ "$2" = 4 ]; then make -C boot armstub64; fi )
}
build circle64 3
build circle64-rpi4 4
build circle64-rpi5 5
echo CIRCLE64_BUILD_OK
