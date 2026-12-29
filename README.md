# ZXV-Pi

**La máquina [ZX-V](https://github.com/cronomantic/ZX-V) en una Raspberry Pi 3B, sin sistema operativo.**

ZX-V es un proyecto de **Cronomantic**: https://github.com/cronomantic/ZX-V.
Su diseño, su especificación, su ROM y su BASIC son obra suya. ZXV-Pi es
una implementación aparte y **no oficial** de su especificación pública,
hecha con su permiso: en lugar de las dos Raspberry Pi Pico 2 de la máquina,
una Raspberry Pi 3B arranca directamente (bare-metal, con
[Circle](https://github.com/rsta2/circle)) y emula la CPU RISC-V y el resto
de la máquina.

*(English: ZXV-Pi runs the ZX-V machine by Cronomantic on a bare-metal
Raspberry Pi 3B. Unofficial; the ZX-V ROM is not included and is fetched
from the official repository by a script.)*

## Qué hace

- **CPU**: el Hazard3 RV32 de la RP2350 a 144 MHz, con un intérprete y un JIT
  de RISC-V a AArch64 (unos 417 MIPS en la Pi 3B). El tiempo va por ciclos
  como el Hazard3: va a la velocidad de la máquina original (en una prueba
  con el emulador oficial, un 1 % más lenta).
- **La máquina**: vídeo por HDMI, sonido (dos AY y canales de muestras, con
  el sintetizador del SDK de ZX-V), teclado USB, mandos USB (aún sin probar con uno real), la tarjeta (`SD:`),
  el disco `ROM:`, el reloj por NTP y el cuadro Wi-Fi de la ROM.
- **ZXV-BENCH** (`bench/zxvbench`): una prueba de velocidad para comparar
  ZXV-Pi, el emulador de ZX-V y la máquina real.
- **ZXV-Spectrum**, un Spectrum 48K y 128K como programa de ZX-V, está
  ahora en su propio repositorio:
  [Menyiques/ZXV-Spectrum](https://github.com/Menyiques/ZXV-Spectrum).

## La ROM no va incluida

La ROM de ZX-V no tiene licencia libre y sigue recibiendo correcciones, así
que ZXV-Pi no la trae. Los scripts de `dist/` la bajan de las
[versiones publicadas](https://github.com/cronomantic/ZX-V/releases) de ZX-V
y copian en la tarjeta, sin cambiar nada, `rom.bin` y `romdisk.bin`:

```
powershell -ExecutionPolicy Bypass -File dist/obtener_rom.ps1 E:\
python dist/obtener_rom.py E:\            # Windows, Linux o Mac
```

Por defecto, la última versión; con `-Tag v1.1.0` / `--tag v1.1.0`, una concreta.
ZXV-Pi está probado con la 1.1.0.

## Usarlo

1. Baja el paquete de la tarjeta de las *releases* de este repositorio
   (o hazlo tú: ver abajo) y copia el contenido de su carpeta `tarjeta` en la
   raíz de una microSD en FAT32.
2. Baja la ROM con uno de los scripts, con la tarjeta como destino.
3. Ponla en una Raspberry Pi 3B con teclado USB y HDMI.

Los programas de la máquina van en la carpeta `zxv` de la tarjeta. El
Wi-Fi se elige desde la propia ROM (EDIT > Wi-Fi) o en `wpa_supplicant.conf`.

Con la ROM 1.3.0 de ZX-V, si hay un mando y ningún teclado, el menú de
arranque se abre solo y se maneja con el mando.

## Compilar

Hace falta la toolchain de Arm `aarch64-none-elf` (probado con la 15.2),
`riscv64-unknown-elf-gcc` para ZXV-BENCH y Python 3.

```
TOOLCHAIN=/ruta/aarch64-15.2/bin bash third_party/build_circle64.sh   # Circle + parches
cd pi && make MACHINE=1                                               # -> pi/zxvpi64.img
```

- `pc/`: la misma máquina como programa de Windows, para probar (`pc/build.sh`).
- `core/`: la CPU (intérprete y JIT), la máquina, la tarjeta y el disco ROM.
- `pi/`: el kernel de la Pi (Circle).
- `dist/hacer_paquete.py`: hace el paquete de la tarjeta, sin la ROM.
- `LEEME.md`: las notas de desarrollo.

## Licencia

ZXV-Pi se publica con la licencia **GPL 3** (`LICENSE`), la de Circle, con
el que se enlaza.

- Circle: GPL 3. Los cambios de ZXV-Pi están en `third_party/patches`.
- wpa_supplicant (hostap): BSD. FatFs: su licencia, tipo BSD.
- SDK de ZX-V (`third_party/zxv_sdk`): MIT, © Cronomantic.
- CoreMark (`bench/coremark`): su licencia (`bench/coremark/LICENSE.md`).
- El paquete de la tarjeta lleva además el firmware de arranque de la
  Raspberry Pi ([raspberrypi/firmware](https://github.com/raspberrypi/firmware))
  y el del Wi-Fi ([RPi-Distro/firmware-nonfree](https://github.com/RPi-Distro/firmware-nonfree)),
  que tienen sus propias licencias.
- La especificación de ZX-V es CC BY 4.0, de Cronomantic. **La ROM de ZX-V
  no forma parte de ZXV-Pi** ni está cubierta por esta licencia.

## Gracias

A **Cronomantic**, por ZX-V y por permitir este proyecto; a
[rsta2](https://github.com/rsta2) por Circle.
