#!/usr/bin/env python3
"""hacer_paquete.py - Hace los paquetes publicables de ZXV-Pi, SIN la ROM de ZX-V.

  python dist/hacer_paquete.py [VERSION]
      ->  dist/out/zxvpi-VERSION-pi3b.zip    (Raspberry Pi 3B)
          dist/out/zxvpi-VERSION-pi400.zip   (Raspberry Pi 4 / 400)
          dist/out/zxvpi-VERSION-pi500.zip   (Raspberry Pi 5 / 500)

Cada paquete coge de tarjeta-maquina/ lo común (cmdline.txt, la plantilla del
Wi-Fi, la carpeta zxv/) y lo de su modelo (kernel, firmware de arranque y del
Wi-Fi), con su propio config.txt, y le añade LEEME.txt, las licencias y los
scripts que bajan la ROM del repositorio oficial. Nunca lleva rom.bin,
romdisk.bin ni lo que la Pi escribe (zxvpi.txt, zxvprefs.txt), y se niega a
seguir si algo del paquete es la ROM.
"""
import hashlib
import os
import sys
import zipfile
from datetime import date

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CARD = os.path.join(ROOT, "tarjeta-maquina")
DIST = os.path.join(ROOT, "dist")
COMMON = ["cmdline.txt", "wpa_supplicant.conf"]
EXTRA = ["LEEME.txt", "obtener_rom.py", "obtener_rom.ps1"]

HDMI = """# 640x480 a 60 Hz (CEA 1), como la máquina; HDMI con sonido
hdmi_force_hotplug=1
hdmi_group=1
hdmi_mode=1
hdmi_drive=2
disable_overscan=1
"""

MODELS = {
    "pi3b": {
        "files": ["bootcode.bin", "start.elf", "fixup.dat", "zxvpi64.img",
                  "firmware/brcmfmac43430-sdio.bin", "firmware/brcmfmac43430-sdio.clm_blob",
                  "firmware/brcmfmac43430-sdio.txt"],
        "licences": ["LEEME-licencias.txt", "LICENCE.broadcom", "LICENCE.cypress", "GPL-2.0.txt"],
        "config": "# ZXV-Pi (máquina) en la Raspberry Pi 3B, 64 bits\n"
                  "arm_64bit=1\nkernel=zxvpi64.img\nkernel_address=0x80000\n" + HDMI,
    },
    "pi400": {
        "files": ["start4.elf", "fixup4.dat", "bcm2711-rpi-400.dtb", "armstub8-rpi4.bin",
                  "zxvpi64-rpi4.img",
                  "firmware/brcmfmac43456-sdio.bin", "firmware/brcmfmac43456-sdio.clm_blob",
                  "firmware/brcmfmac43456-sdio.txt"],
        "licences": ["LEEME-licencias.txt", "LICENCE.broadcom", "LICENCE.synaptics"],
        "config": "# ZXV-Pi (máquina) en la Raspberry Pi 4 / 400, 64 bits\n"
                  "arm_64bit=1\nkernel=zxvpi64-rpi4.img\nkernel_address=0x80000\n"
                  "armstub=armstub8-rpi4.bin\n" + HDMI.replace(
                      "con sonido\n", "con sonido\n# (el sonido sale por la micro-HDMI 0)\n"),
    },
    "pi500": {
        "files": ["bcm2712-rpi-500.dtb", "overlays/bcm2712d0.dtbo", "zxvpi64-rpi5.img",
                  "firmware/brcmfmac43455-sdio.raspberrypi,5-model-b.bin", "firmware/brcmfmac43455-sdio.raspberrypi,5-model-b.clm_blob",
                  "firmware/brcmfmac43455-sdio.raspberrypi,5-model-b.txt"],
        "licences": ["LEEME-licencias.txt", "LICENCE.cypress", "GPL-2.0.txt"],
        "config": "# ZXV-Pi (máquina) en la Raspberry Pi 5 / 500, 64 bits (experimental)\n"
                  "arm_64bit=1\nkernel=zxvpi64-rpi5.img\nkernel_address=0x80000\n" + HDMI.replace(
                      "con sonido\n", "con sonido\n# (el sonido sale por la micro-HDMI 0)\n"),
    },
}

ver = sys.argv[1] if len(sys.argv) > 1 else date.today().strftime("%Y%m%d")

# Huellas de todas las ROM conocidas (dl/), para no colarlas nunca
banned = set()
for d, _, fs in os.walk(os.path.join(ROOT, "dl")):
    for f in fs:
        if f in ("rom.bin", "romdisk.bin") or f.endswith(".uf2"):
            banned.add(hashlib.sha256(open(os.path.join(d, f), "rb").read()).hexdigest())

zxv = sorted(os.listdir(os.path.join(CARD, "zxv")))
os.makedirs(os.path.join(DIST, "out"), exist_ok=True)
for model, spec in MODELS.items():
    name = f"zxvpi-{ver}-{model}"
    files = []      # (contenido, nombre en el zip)
    for rel in COMMON + spec["files"] + [f"zxv/{f}" for f in zxv]:
        files.append((open(os.path.join(CARD, rel), "rb").read(), f"{name}/tarjeta/{rel}"))
    files.append((spec["config"].replace("\n", "\r\n").encode("utf-8"), f"{name}/tarjeta/config.txt"))
    for f in EXTRA:
        files.append((open(os.path.join(DIST, f), "rb").read(), f"{name}/{f}"))
    files.append((open(os.path.join(ROOT, "LICENSE"), "rb").read(), f"{name}/licencias/LICENSE"))
    for f in spec["licences"]:
        files.append((open(os.path.join(DIST, "licencias", f), "rb").read(), f"{name}/licencias/{f}"))

    for body, arc in files:
        if hashlib.sha256(body).hexdigest() in banned or b"ZXVROMD1" in body[:16]:
            sys.exit(f"ERROR: {arc} es (o contiene) la ROM de ZX-V: no se publica")
        if arc.split("/")[-1].lower() in ("rom.bin", "romdisk.bin", "48.rom"):
            sys.exit(f"ERROR: {arc}: las ROM no se publican")

    out = os.path.join(DIST, "out", name + ".zip")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for body, arc in files:
            z.writestr(arc, body)
    print(f"{out}: {os.path.getsize(out) // 1024} KB, {len(files)} ficheros, sin ROM")
