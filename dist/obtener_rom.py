#!/usr/bin/env python3
"""obtener_rom.py - Baja la ROM de ZX-V de su repositorio oficial y la deja en la tarjeta.

ZX-V es un proyecto de Cronomantic: https://github.com/cronomantic/ZX-V
ZXV-Pi no incluye su ROM: este script la baja de las versiones publicadas
y deja en la tarjeta, sin cambiar nada, los dos ficheros que usa ZXV-Pi:

  rom.bin      la ROM (el BASIC y el sistema)
  romdisk.bin  el disco ROM: (los ejemplos)

Las releases nuevas de ZX-V traen zxv-rom.zip con esos dos ficheros y un
manifest.json (dirección, tamaño y sha256 de cada uno), que se comprueba.
Si la release no lo trae (la v1.1.0 y anteriores), se sacan de zxv_cpu.uf2,
dentro de zxv-uf2.zip.

Uso:
  python obtener_rom.py E:\\            (la raíz de la tarjeta de la Pi)
  python obtener_rom.py E:\\ --tag v1.1.0   (una versión concreta)
  python obtener_rom.py E:\\ --zip zxv-rom.zip   (un zip ya bajado: zxv-rom.zip
                                               o zxv-uf2.zip)

Solo usa la biblioteca estándar de Python 3.
"""
import argparse
import hashlib
import io
import json
import os
import struct
import sys
import urllib.request
import zipfile

REPO = "cronomantic/ZX-V"
ROM_ASSET = "zxv-rom.zip"       # rom.bin, romdisk.bin y manifest.json
ASSET = "zxv-uf2.zip"           # respaldo: el UF2 de la Pico CPU
UF2 = "zxv_cpu.uf2"
UA = "zxv-pi-obtener-rom"

# Dónde los carga ZXV-Pi en la flash de la máquina (lo que pide manifest.json)
ROM_ADDR = 0x10040000
ROMDISK_ADDR = 0x10400000
PIF_INTERFACE = 7               # la interfaz con la plataforma que implementa ZXV-Pi

# Dónde están dentro del UF2 de la Pico CPU (comprobado con la 1.0.1 y la 1.1.0)
ROM_START = 0x10042000          # la ROM, hasta el final de ese tramo
ROMDISK_START = 0x10182000      # el disco ROM, con su cabecera ZXVROMD1
ROM_MAX = 0x80000
ROMDISK_MAX = 0x27B000

UF2_MAGIC0, UF2_MAGIC1, UF2_MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30


def fail(msg):
    sys.exit("ERROR: " + msg)


def get(url, accept=None):
    req = urllib.request.Request(url, headers={"User-Agent": UA})
    if accept:
        req.add_header("Accept", accept)
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def download_zip(tag):
    api = f"https://api.github.com/repos/{REPO}/releases/" + (f"tags/{tag}" if tag else "latest")
    try:
        rel = json.loads(get(api, "application/vnd.github+json"))
    except Exception as e:
        fail(f"no se pudo leer la release de {REPO} ({e})")
    assets = {a.get("name"): a for a in rel.get("assets", [])}
    for name in (ROM_ASSET, ASSET):
        a = assets.get(name)
        if a:
            print(f"ZX-V {rel.get('tag_name')}: bajando {name} ({a.get('size', 0) // 1024} KB)...")
            return rel.get("tag_name"), get(a["browser_download_url"])
    fail(f"la release {rel.get('tag_name')} no tiene {ROM_ASSET} ni {ASSET}")


def from_rom_zip(z):
    """zxv-rom.zip: rom.bin y romdisk.bin tal cual, comprobados con manifest.json."""
    def member(fname):
        n = next((n for n in z.namelist() if n.split("/")[-1] == fname), None)
        if not n:
            fail(f"{ROM_ASSET} no trae {fname}")
        return z.read(n)
    try:
        man = json.loads(member("manifest.json"))
    except ValueError:
        fail("manifest.json no es JSON válido")
    # {"format": 1, "version": "1.2.0", "interface": 7,
    #  "rom": {"file": "rom.bin", "address": "0x10040000", "max_size", "size", "sha256"},
    #  "romdisk": {"file": "romdisk.bin", "address": "0x10400000", ...}}
    iface = man.get("interface")
    print(f"  manifiesto: ZX-V {man.get('version', '?')}, interfaz {iface if iface is not None else '?'}")
    if isinstance(iface, int) and iface > PIF_INTERFACE:
        print(f"  AVISO: esta ROM conoce la interfaz {iface} y ZXV-Pi llega a la {PIF_INTERFACE}: "
              "funcionará, pero puede que algo nuevo no esté en ZXV-Pi")
    out = []
    for key, fname, addr in (("rom", "rom.bin", ROM_ADDR), ("romdisk", "romdisk.bin", ROMDISK_ADDR)):
        info = man.get(key)
        if not isinstance(info, dict):
            fail(f"manifest.json no describe {key}")
        body = member(info.get("file") or fname)
        want = info.get("address")
        want = int(want, 0) if isinstance(want, str) else want
        if want != addr:
            fail(f"{fname} va en {want:#x} según el manifiesto y ZXV-Pi lo carga en {addr:#x}: "
                 "esta versión de ZX-V ha cambiado la flash; prueba con --tag v1.1.0 y avisa en ZXV-Pi")
        if info.get("size") is not None and int(info["size"]) != len(body):
            fail(f"{fname}: el tamaño no coincide con el manifiesto")
        if info.get("max_size") is not None and len(body) > int(info["max_size"]):
            fail(f"{fname}: más grande que su hueco en la flash")
        if info.get("sha256") and hashlib.sha256(body).hexdigest() != info["sha256"].lower():
            fail(f"{fname}: el sha256 no coincide con el manifiesto (zip dañado)")
        out.append((fname, body))
    if out[1][1][:8] != b"ZXVROMD1":
        fail("romdisk.bin no empieza por ZXVROMD1")
    return out


def from_uf2_zip(z):
    name = next((n for n in z.namelist() if n.split("/")[-1] == UF2), None)
    if not name:
        fail(f"{ASSET} no trae {UF2}")
    ranges = uf2_flash(z.read(name))
    rom = slice_from(ranges, ROM_START)
    disk = slice_from(ranges, ROMDISK_START)
    if not rom or not 0x10000 <= len(rom) <= ROM_MAX:
        fail("no encuentro la ROM donde esperaba: esta versión de ZX-V ha cambiado la flash; "
             "prueba con --tag v1.1.0 y avisa en ZXV-Pi")
    if not disk or disk[:8] != b"ZXVROMD1":
        fail("no encuentro el disco ROM (ZXVROMD1) donde esperaba; prueba con --tag v1.1.0")
    dsize = struct.unpack("<I", disk[8:12])[0]
    if not 16 <= dsize <= min(len(disk), ROMDISK_MAX):
        fail("el tamaño del disco ROM no cuadra")
    return [("rom.bin", rom), ("romdisk.bin", disk[:dsize])]


def uf2_flash(data):
    """Los bloques del UF2 -> {dirección: bytes} juntando los tramos seguidos."""
    blocks = []
    for off in range(0, len(data) - 511, 512):
        b = data[off:off + 512]
        m0, m1, flags, addr, size = struct.unpack("<5I", b[:20])
        if m0 != UF2_MAGIC0 or m1 != UF2_MAGIC1 or struct.unpack("<I", b[508:])[0] != UF2_MAGIC_END:
            continue
        if flags & 1:
            continue
        blocks.append((addr, b[32:32 + size]))
    blocks.sort(key=lambda t: t[0])
    ranges = []
    for addr, payload in blocks:
        if ranges and ranges[-1][0] + len(ranges[-1][1]) == addr:
            ranges[-1][1].extend(payload)
        else:
            ranges.append([addr, bytearray(payload)])
    return ranges


def slice_from(ranges, start):
    for base, body in ranges:
        if base <= start < base + len(body):
            return bytes(body[start - base:])
    return None


def main():
    ap = argparse.ArgumentParser(description="Baja la ROM de ZX-V (github.com/cronomantic/ZX-V) para ZXV-Pi")
    ap.add_argument("destino", help="carpeta donde dejar rom.bin y romdisk.bin (la raíz de la tarjeta)")
    ap.add_argument("--tag", help="versión de ZX-V (por ejemplo v1.1.0); si no, la última")
    ap.add_argument("--zip", help="usar un zip ya bajado (zxv-rom.zip o zxv-uf2.zip)")
    a = ap.parse_args()

    if not os.path.isdir(a.destino):
        fail(f"no existe la carpeta {a.destino}")
    if a.zip:
        tag, zdata = "(zip local)", open(a.zip, "rb").read()
    else:
        tag, zdata = download_zip(a.tag)
    try:
        with zipfile.ZipFile(io.BytesIO(zdata)) as z:
            names = [n.split("/")[-1] for n in z.namelist()]
            files = from_rom_zip(z) if "manifest.json" in names else from_uf2_zip(z)
    except zipfile.BadZipFile:
        fail("el fichero bajado no es un zip válido")

    for fname, body in files:
        with open(os.path.join(a.destino, fname), "wb") as f:
            f.write(body)
        print(f"  {fname}: {len(body)} bytes")
    print(f"Listo: ROM de ZX-V {tag} en {a.destino}")
    print(f"ZX-V es un proyecto de Cronomantic: https://github.com/{REPO}")


if __name__ == "__main__":
    main()
