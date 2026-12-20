#!/usr/bin/env python3
"""hacer_paquete.py - Hace el paquete publicable de ZXV-Pi, SIN la ROM de ZX-V.

  python dist/hacer_paquete.py [VERSION]   ->  dist/out/zxvpi-VERSION.zip

Coge tarjeta-maquina/ (menos rom.bin, romdisk.bin y lo que la Pi escribe:
zxvpi.txt, zxvprefs.txt) y le añade LEEME.txt, las licencias (dist/licencias, LICENSE) y los scripts que bajan la ROM
del repositorio oficial. Se niega a seguir si algo del paquete es la ROM.
"""
import hashlib
import os
import sys
import zipfile
from datetime import date

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CARD = os.path.join(ROOT, "tarjeta-maquina")
DIST = os.path.join(ROOT, "dist")
SKIP = {"rom.bin", "romdisk.bin", "zxvpi.txt", "zxvprefs.txt"}
EXTRA = ["LEEME.txt", "obtener_rom.py", "obtener_rom.ps1"]

ver = sys.argv[1] if len(sys.argv) > 1 else date.today().strftime("%Y%m%d")
name = f"zxvpi-{ver}"

# Huellas de todas las ROM conocidas (dl/), para no colarlas nunca
banned = set()
for d, _, fs in os.walk(os.path.join(ROOT, "dl")):
    for f in fs:
        if f in ("rom.bin", "romdisk.bin") or f.endswith(".uf2"):
            banned.add(hashlib.sha256(open(os.path.join(d, f), "rb").read()).hexdigest())

files = []
for d, _, fs in os.walk(CARD):
    for f in sorted(fs):
        if f.lower() in SKIP:
            continue
        full = os.path.join(d, f)
        files.append((full, f"{name}/tarjeta/" + os.path.relpath(full, CARD).replace(os.sep, "/")))
for f in EXTRA:
    files.append((os.path.join(DIST, f), f"{name}/{f}"))
files.append((os.path.join(ROOT, "LICENSE"), f"{name}/licencias/LICENSE"))
for f in sorted(os.listdir(os.path.join(DIST, "licencias"))):
    files.append((os.path.join(DIST, "licencias", f), f"{name}/licencias/{f}"))

for full, arc in files:
    body = open(full, "rb").read()
    if hashlib.sha256(body).hexdigest() in banned or b"ZXVROMD1" in body[:16]:
        sys.exit(f"ERROR: {arc} es (o contiene) la ROM de ZX-V: no se publica")

os.makedirs(os.path.join(DIST, "out"), exist_ok=True)
out = os.path.join(DIST, "out", name + ".zip")
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    for full, arc in files:
        z.write(full, arc)
        print(f"  {arc}")
print(f"{out}: {os.path.getsize(out) // 1024} KB, sin ROM")
