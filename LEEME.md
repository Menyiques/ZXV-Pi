# ZXV-Pi — banco de velocidad (Raspberry Pi 3B)

Implementación propia y **no oficial** de la especificación ZX-V v1.0 (CC BY 4.0, cronomantic).
Fase actual: medir si un intérprete RV32 en bare-metal es lo bastante rápido.

## Resultado en PC (16-12-2026)
- CoreMark (perfil ZX-V completo, `-O2` y `-Os` con Zcmp): **Correct operation validated**.
- 516 MIPS, 2142 iteraciones/s. Como referencia, un Hazard3 a 144 MHz da unas 550 iteraciones/s.

## JIT RV32 -> AArch64 (core/jit_a64.c)
- Intérprete en la Pi real (32 bits): 40,4 MIPS a 1200 MHz. No basta.
- JIT: 24 de los 31 registros RISC-V en registros del ARM; las instrucciones raras las hace el intérprete.
  El código automodificable se detecta con un mapa de 16 bytes y una comprobación exacta por media palabra.
- Validación: `bench/isatest.c` da el mismo hash en QEMU riscv32 (referencia independiente), en el intérprete y en el JIT; CoreMark se valida con el JIT.
- **Pi 3B real con JIT: 417,4 MIPS** (10 veces el intérprete, 2,9 veces la máquina real a 144 MHz).
- Tarjeta de 64 bits: carpeta `tarjeta64\` (kernel `zxvbench64.img`, `arm_64bit=1`). Ejecuta isatest y CoreMark.
- Toolchain: Arm GNU 15.2 `aarch64-none-elf` en `C:\CLAUDE\toolchains\aarch64-15.2`; Circle de 64 bits en `third_party\circle64` (clon propio: heap ejecutable para el JIT).
- QEMU: `qemu-system-aarch64 -M raspi3b -kernel pi\zxvbench64.img -serial stdio`.

## Probar en la Pi 3B (unos 10 minutos)

**Opción A — tarjeta libre** (recomendada):
1. Formatea la tarjeta en FAT32.
2. Copia en su raíz todo el contenido de la carpeta `tarjeta\`.

**Opción B — tarjeta de Next Baremetal:**
1. Copia `tarjeta\zxvbench.img` en su raíz.
2. Haz una copia de `config.txt` y cambia en él la línea `kernel=kernel8-32.img` por `kernel=zxvbench.img`.
3. Al terminar, vuelve a dejar la línea como estaba.

Arranca con el HDMI conectado. Tras unos 30 s, la pantalla muestra:
- la salida de CoreMark;
- **MIPS** y el porcentaje respecto a 144 MHz;
- reloj del ARM, temperatura y estado de *throttling*.

Si aparece "SUBTENSION", el resultado está falseado por la fuente de alimentación.

## Cómo leer el número

| MIPS en la Pi | Qué significa |
|---|---|
| ≥ 144 | Sobra velocidad |
| 70–144 | Vale para todo lo sincronizado a VBLANK (que es lo que exige la spec) |
| < 70 | Hace falta un JIT |

## Compilar
- Programa invitado: `sh bench/build_guest.sh` (MSYS2, riscv64-unknown-elf-gcc 15.1).
- Arnés de PC: `gcc -O2 -o bench/out/host_pc.exe bench/host_pc.c core/rv32.c`.
- Kernel: `MSYSTEM=MINGW64 /c/msys64/usr/bin/bash -lc 'cd /c/CLAUDE/ZXV-Pi/pi && make'`, o `make QEMU=1` para QEMU raspi2b (`-bios zxvbench-qemu.img`).
- `third_party\circle*` son enlaces (junction) al Circle de Next Baremetal.

## La máquina (vídeo, sonido, teclado)

Núcleo portable en `core/zxv_machine.c` según la especificación pública:
área de sistema, vídeo (modos 0/1, VSIZE, paletas, remapeo, scroll, tabla por
línea), colas del AY y del beeper, subida de muestras, teclado (mapa HID,
matriz del Spectrum, cola con repetición), mandos y ratón, VBLANK a 60 Hz
(interrupción externa, `mip.MEIP`) e interfaz con la plataforma en
`0x2000_1240` (versión 5, ranuras custom-0 en la zona de firmware). El sonido
lo sintetiza el código del SDK de ZX-V (MIT, `third_party/zxv_sdk`).

- PC: `sh pc/build.sh` → `pc/zxv_pc.exe programa.bin` (ventana) o
  `--headless N prog.bin img.bmp sonido.wav [--type TEXTO]`.
- Programa de prueba propio: `sh guest/build.sh` → `guest/out/demo.bin`.
- Pi: `make MACHINE=1` en `pi/` → `zxvpi64.img`; tarjeta en `tarjeta-maquina/`
  (640x480 a 60 Hz, sonido por HDMI; `sounddev=sndpwm` en `cmdline.txt` para
  el jack). Teclado USB con distribución española.
- `KBD_INFO` (`0x2000_0531`, ZX-V 1.3.0): `zxv_keyboard ()`. En la Pi vale 1 al
  encender, 0 al reconocer un teclado USB y otra vez 1 si se quita; en el PC,
  0, o 1 con `--no-keyboard`.

**La tarjeta de la máquina (`SD:`)** — `core/zxv_fs.c` hace las 14 funciones
de ficheros de la interfaz (§7.7): unidades `SD:`/`ROM:`/`EXT:` (sin disco ROM
todavía: `ZXV_E_NOENT`; `EXT:` sin servidor: `ZXV_E_OFFLINE`), carpeta actual,
`.` y `..`, nombres válidos, sin distinguir mayúsculas y con la grafía del
disco, 8 ficheros y 4 carpetas, listados en orden alfabético, buffers de la
CPU y los códigos de error. Lo leído en memoria con código se invalida (JIT
incluido). Motores: una carpeta en el PC (`zxv_pc --sd CARPETA ...`, `pc/fs_win.c`)
y la carpeta `zxv/` de la propia tarjeta en la Pi, con FatFs (`pi/fs_fatfs.cpp`;
la crea si no está). Sin reloj en hora, los ficheros se fechan el 1-1-2026.

Prueba: `guest/fstest.c` (75 comprobaciones): en el PC
`pc/zxv_pc.exe --sd CARPETA_VACIA --headless 30 guest/out/fstest.bin x.bmp x.wav`;
en la Pi, `zxvprog=fstest` en `cmdline.txt` (el informe sale por el puerto serie).
En QEMU: `python -I tools/mkfat32.py sd.img 64` y
`-drive file=sd.img,if=sd,format=raw -append "zxvprog=fstest"`.

**Mandos** (§6.3, `core/zxv_joy.h`): en la Pi, los que entiende Circle
(Xbox 360/One, PS3/PS4, 8BitDo, Switch Pro y HID genéricos), `upad1`–`upad4`
→ `JOY0`–`JOY3`, el siguiente ocupa el hueco del que se quita; el aro del de
Xbox 360 enseña su cuadrante. En el PC, XInput. La demo los enseña (una fila
por mando); sin ventana: `--joy N BITS`.

**La ROM oficial, de prueba (uso personal hasta tener permiso del autor):**
`dl/rom/rom.bin` son los bytes tal cual de la zona de la ROM del firmware
oficial (`zxv_cpu.uf2`, desde 0x10042000), sin desensamblar ni cambiar nada;
`romdisk.bin` viene sin tocar en el paquete de Windows. En la Pi, si
`rom.bin` (y `romdisk.bin`) están en la raíz de la tarjeta, arranca la ROM en
0x1004_0000; si no, la demo. En el PC: `zxv_pc --sd CARPETA --rom rom.bin
--romdisk romdisk.bin [--prefs N] [--trace-csr] ...`. Probado: arranca el BASIC 1.0.1,
ejecuta programas, `SAVE` y `CAT` en la tarjeta.

**ROM 1.1.0 (19-12-2026):** `dl/v1.1.0/rom/` (rom.bin 425216 bytes, desde
0x10042000 del `zxv_cpu.uf2` de la 1.1.0; romdisk.bin del zip de Windows).
Misma interfaz (v5): arranca sin cambios. Trae el menú de arranque (bit 1 de
`PREFS`) con el Cargador. Las preferencias (menú, clic, idioma) las guarda la
Pi en `SD:/zxvprefs.txt` (`prefs=N`, `lang=N`) cuando la ROM las cambia, y las
lee al encender. En el PC, `--prefs 2` arranca en el menú. Probado: PC (menú,
Cargador, `CAT "ROM:"`, `alice.bas`) y QEMU (menú leído de zxvprefs.txt).

**El disco ROM (`ROM:`)** — `core/zxv_romdisk.c`: solo lectura sobre
`romdisk.bin` cargado en la flash (0x1040_0000). Formato `ZXVROMD1`: cabecera
(firma, tamaño, nº de entradas) y entradas de 80 bytes (nombre[64], attr,
tamaño, posición o primer hijo, nº de hijos); la 0 es la raíz. Probado: `CAT
"ROM:"`, `LOAD "ROM:sentry.bas"` + `RUN`, `LOAD "ROM:hello.zxv"`.

**La hora** — la Pi no tiene reloj. Por WiFi (si `wpa_supplicant.conf` de la
raíz tiene una red que no sea `TU_RED`; firmware en `firmware/`, copiado del
proyecto del Next; `hostap` copiado a `circle64/addon/wlan`) o con el cable de
red puesto (`zxvnet=wlan|eth|off` lo fuerza), al arrancar pide la dirección por DHCP y la hora a `pool.ntp.org` (NTP), y la renueva
cada hora; mientras tanto la máquina sigue (no espera). Hora local = UTC +
`zxvtz` minutos (60 por omisión, España peninsular; 0 en Canarias) y una hora
más en verano con la regla europea (`zxvdst=0` la quita). `zxvntp=servidor`
cambia el servidor. El registro (lo del puerto serie) se guarda en `zxvpi.txt` de la raíz cada 10 s los 3 primeros minutos y luego cada minuto. Todo en `cmdline.txt`, en la misma línea. Sin red ni
`clock_set`, la ROM dice que el reloj no tiene hora.

**El cuadro Wi-Fi de la ROM (19-12-2026)** — con el chip WiFi en marcha la
interfaz pasa a la versión 7 (`host.wifi`): **EDIT > Wi-Fi** enseña la red,
el estado, la IP y el nombre (`ZX-V-` + los dos últimos bytes de la MAC, que
es también el nombre DHCP), busca redes, se une (con contraseña o abierta) y
desconecta. La red elegida se escribe en `wpa_supplicant.conf` (conserva
`country=`), así que al encender se vuelve a unir sola. Ahora el WiFi arranca
siempre aunque no haya red (o esté `TU_RED`, que se cambia por un fichero sin
redes); el cable solo con `zxvnet=eth`. Por debajo, funciones `zxv_wpa_*`
añadidas a `circle64/addon/wlan/hostap/wpa_supplicant/main_circle.cpp`
(estado, búsqueda, lista de la tabla de BSS, unirse, salir). Estados (vistos
en el cuadro de la ROM con `zxv_pc --wifi N`): 0 sin radio, 1 sin red, 2
conectando, 3 conectada, 4 contraseña incorrecta, 5 no encuentra la red, 6
no conecta. Emparejar un PC (la carga por red de `zxv-link`) no está: el
cuadro espera hasta Esc. Con la versión 7 también se ve **Actualizar
firmware**: dice que falta `zxv-update.bin` (en la Pi se copia `rom.bin`).
Probado con el simulador del PC; QEMU no tiene el chip WiFi.

**La velocidad: ciclos como el Hazard3** — la máquina va a 144 MHz: 2,4
millones de *ciclos* por imagen, como el emulador oficial. `rv_cycles()`
(`core/rv32.c`) da los de cada instrucción según la tabla pública del Hazard3
("Instruction Cycle Counts"): 1 casi todas; carga +1 si la siguiente usa el
valor; JAL/JALR/MRET 2; DIV/REM 18-19; ECALL/EBREAK 3; AMO 4; Zcmp 1+n...; y
los saltos condicionales, 1 si aciertan la predicción (atrás tomado, adelante
no tomado) o 2. El intérprete lo suma por instrucción y el JIT por bloque (más
el fallo de predicción en cada salida). `minstret`/`mcycle` cuentan ciclos.
Cada salto tomado cuesta además +1 si el destino es una instrucción de 32
bits sin alinear, y +`RV_FLASH_JUMP` (2) si va a la flash: la espera del XIP,
que la spec cuenta (D197) sin dar cifras; calibrado con el emulador oficial
(un `FOR` de BASIC con `PRINT AT`: 800.000 vueltas allí en lo que aquí
1.000.000; con el +2 la diferencia es del 1 %). Contando instrucciones iba un
34 % más rápido; con ciclos y sin la flash, un 25 %. `-DRV_ONE_CYCLE`
vuelve al modelo de un ciclo por instrucción.

**ZXV-BENCH: comparar ZXV-Pi, el emulador de Windows y la máquina real
(20-12-2026)** — `bench/zxvbench/` (`sh build.sh` → `out/zxvbench.zxv`,
programa nativo con el SDK de `docs/zxv/sdk`; la cabecera la pone
`tools/mkzxv.py`). Siete pruebas de ~1 s en la máquina real (ALU, MUL/DIV,
memoria, saltos, llamadas, VRAM, llamadas a la API), con las interrupciones
desactivadas. Por prueba saca `us` (time_us), `ciclos` (mcycle), `instr`
(minstret), CPI, MHz (ciclos/us) y una suma de comprobación que debe salir
igual en las tres. Al final, el total y, si el reloj está en hora, cuánto mide
`time_us` entre dos cambios de segundo del reloj (en un emulador que no llega
a su ritmo, `time_us` y el reloj no coinciden). Lo guarda en `zxvbench.txt`.
- Cómo se usa: `LOAD "zxvbench"`. En la Pi va en `zxv/` de la tarjeta
  (`tarjeta-maquina/zxv/`); en el emulador de Windows, en su carpeta de
  tarjeta o con `zxv zxvbench.zxv`; en la máquina real, en la microSD.
- Lo que hay que comparar son los `us` de cada prueba (y las sumas). En
  ZXV-Pi `mcycle` y `minstret` cuentan lo mismo (ciclos del modelo), así que
  su CPI es siempre 1,00; en la máquina real el CPI es el de verdad.
- PC y QEMU (kernel de la Pi, JIT): las mismas sumas (total `4E1981B5`),
  7,563 s en total; ALU 1.333.334 us, MUL/DIV 1.249.900, MEMORIA 1.160.572,
  SALTOS 1.152.519, LLAMADA 1.067.307, VRAM 1.043.657, API 555.584.
- `tools/mkfat32.py` acepta `CARPETA:fichero` (para meter `zxv:...` en las
  tarjetas de QEMU).

**Modelo de ciclos con la máquina real (20-12-2026)** — Cronomantic pasó
ZXV-BENCH en la máquina de verdad (`bench/zxvbench/resultados/`). Las
instrucciones coinciden con las nuestras en todo menos API; los ciclos
diferían un 5 % (ALU +8,8 %, VRAM +16 %...). Cambios (intérprete y JIT):
- Saltos condicionales: BTB de una entrada (último salto hacia atrás tomado).
  Acierta: 1 ciclo y sin el +1 del destino sin alinear; tomado sin estar: 2;
  en el BTB y no tomado: 2 y lo vacía (`rv_cpu.btb`, `RV_BTB` en rv32.h).
- `divu`/`remu`: 19 ciclos (la documentación dice 18; también podría ser un
  ciclo por usar en el divisor el resultado de la instrucción anterior: la
  prueba no lo distingue).
- `sb`/`sh`: 0,3 ciclos más de media (`RV_SUBSTORE`, `rv_cpu.sfrac`; 0,299 y
  0,307 en dos pruebas).
- `time_us` (PIF): 2 ciclos más por llamada; los ciclos que cobra un servicio
  se suman a instret y se restan del presupuesto (`L_CUSTOM`).
- Resultado: total −0,20 % (ALU −0,26, MUL/DIV −0,04, MEMORIA −0,09, SALTOS
  −0,09, LLAMADA −0,62, VRAM +0,02, API −0,41 %). PC y QEMU (JIT) iguales.
  El ajuste de la flash (`RV_FLASH_JUMP`, hecho con el emulador web y el
  modelo viejo) no se ha vuelto a medir.
- Para calibrar: `gcc -DRV_STATS` del arnés del PC hace que `minstret` cuente
  instrucciones de verdad, y `ZXV_CTR=1` saca los contadores en cada lectura.
- El Makefile de la Pi no recompilaba `zxvpi.o` ni `zxv_fs.o` al cambiar
  `rv32.h` (la CPU fallaba en la primera instrucción): ya dependen de él.

**Imágenes lentas (20-12-2026)** — en la Pi, ZXV-BENCH perdió 2,4 s de tiempo
real (en el último tramo). El kernel apunta en `zxvpi.txt`, una vez por
segundo como mucho, `lentas N/60 (peor X us, emular Y ms/s), pc, ciclos;
interp, salidas, mem lenta, bloques, vaciados`. En QEMU sale en la prueba API:
cada `time_us` es una instrucción custom que el JIT no traducía (salía al
despachador y la hacía el intérprete), y el `jalr` a la API de la ROM (en la
flash) también salía, porque `rt_ind` solo buscaba en la RAM. Arreglado:
- `OP_CUSTOM` se traduce: acaba el bloque y llama a `rt_custom` → `jit_custom`
  (registros del invitado a `rv_cpu.x[]`, instret al día para el servicio,
  sale al despachador solo si el servicio para, cambia el pc o vacía la caché).
- `rt_ind` busca también en la flash ejecutable (`flashtab` va detrás de
  `ramtab`).
- QEMU, segundo de la prueba API: salidas 8.003.158 → 919, interpretadas
  982.301 → 39; mismos ciclos; isatest `24fb8f74` igual que el intérprete y
  CoreMark validado. La línea de `zxvpi.txt` cuenta también los servicios.
- En la Pi real con ese kernel: de borde a borde 7,309 s frente a 8 de reloj
  (antes 2,36 s perdidos, ahora 0,69). Quedaba la prueba API a ~1,4× tiempo
  real y la espera al cambio de segundo (llama a `clock_get` sin parar).
- Arreglo 2: el JIT calcula `time_us` en línea (campos `tus_*` de `rv_cpu`,
  que la máquina pone en cada porción; `J_TUSK` = instret + presupuesto de
  entrada − `tus_base`), sin llamar al servicio; `ClockGet` de la Pi guarda
  el resultado mientras no cambie el segundo. En QEMU la prueba API baja de
  1,78 a 1,05 s por segundo; ciclos y sumas iguales. Pendiente: Pi real.
- Pi real con el arreglo 2: peor (7,458 s frente a 10) porque la fuente daba
  subtensión (el rayo): el firmware bajó el ARM a 600 MHz (en reposo, ocupado
  23 % → 46 %). La línea de cada 300 imágenes dice ahora `ARM N MHz, N C` y
  `SUBTENSION` si la hay. Para medir tiempos hace falta una fuente buena
  (5,1 V, 2,5 A).
- La tarea de la hora ya no llena el registro sin red: reintenta a 30 s,
  60, 120... (máx. 32 min) y anota solo el primer fallo de cada racha.

**Publicar (20-12-2026): permiso del autor, sin ROM** — Cronomantic deja
publicar ZXV-Pi con estas condiciones: la ROM no va en el paquete (no es
libre y sigue con correcciones), se baja de su repositorio con un script; se
indica su autoría y se enlaza https://github.com/cronomantic/ZX-V.
- `dist/obtener_rom.py` y `dist/obtener_rom.ps1`: bajan `zxv-uf2.zip` de la
  release (la última o `--tag`/`-Tag`) y sacan de `zxv_cpu.uf2`, sin tocar,
  `rom.bin` (de 0x10042000 al final de ese tramo) y `romdisk.bin`
  (0x10182000, su tamaño en la cabecera `ZXVROMD1`). Probados: dan lo mismo,
  byte a byte, que `dl/` para la 1.1.0 y la 1.0.1.
- `python dist/hacer_paquete.py VERSION` → `dist/out/zxvpi-VERSION.zip`:
  `tarjeta-maquina/` sin la ROM + `dist/LEEME.txt` + los scripts. Se niega a
  seguir si algún fichero coincide con una ROM de `dl/`.
- `.gitignore`: fuera `dl/`, `rom.bin`, `romdisk.bin`, `*.uf2`, las copias de
  la documentación del autor (`docs/zxv/*.md`) y Circle.
- Circle es GPL 3: el kernel publicado obliga a publicar el código. Lo
  cambiado en Circle está en `third_party/patches/circle-hostap-zxv.patch`
  (las funciones `zxv_wpa_*` de wpa_supplicant); Circle base: commit
  `7a81e1b` (configurado con `build_circle64.sh`).

**La ROM oficial no está aún:** no se publica `rom.bin` suelto y el contrato
de arranque (`zxv_internal.h`) no es público. Petición al autor en
`docs/peticion_autor.md`.
