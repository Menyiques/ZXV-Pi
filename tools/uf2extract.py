"""uf2extract.py -- desempaqueta un UF2 (contenedor de bloques de 512 bytes).

  uf2extract.py fichero.uf2                  lista los tramos de direcciones
  uf2extract.py fichero.uf2 DESDE HASTA out  copia [DESDE, HASTA) tal cual

No interpreta el contenido: solo junta los datos de cada bloque en su dirección.
"""
import struct
import sys

MAGIC0, MAGIC1, MAGIC_END = 0x0A324655, 0x9E5D5157, 0x0AB16F30


def blocks(path):
    data = open(path, "rb").read()
    for off in range(0, len(data) - 511, 512):
        b = data[off:off + 512]
        m0, m1, flags, addr, size, blkno, nblk, fam = struct.unpack("<8I", b[:32])
        if m0 != MAGIC0 or m1 != MAGIC1 or struct.unpack("<I", b[508:512])[0] != MAGIC_END:
            continue
        if flags & 1:          # "not main flash"
            continue
        yield addr, b[32:32 + size], fam


def main():
    path = sys.argv[1]
    bl = sorted(blocks(path), key=lambda t: t[0])
    if len(sys.argv) == 2:
        fams = sorted({f for _, _, f in bl})
        print("familias:", [hex(f) for f in fams], "bloques:", len(bl))
        start = prev_end = None
        for addr, payload, _ in bl:
            if start is None:
                start, prev_end = addr, addr + len(payload)
            elif addr == prev_end:
                prev_end = addr + len(payload)
            else:
                print(f"  {start:#010x} - {prev_end:#010x}  ({(prev_end - start) // 1024} KB)")
                start, prev_end = addr, addr + len(payload)
        if start is not None:
            print(f"  {start:#010x} - {prev_end:#010x}  ({(prev_end - start) // 1024} KB)")
        return
    lo, hi, out = int(sys.argv[2], 0), int(sys.argv[3], 0), sys.argv[4]
    img = bytearray(b"\xff" * (hi - lo))
    for addr, payload, _ in bl:
        for i, byte in enumerate(payload):
            a = addr + i
            if lo <= a < hi:
                img[a - lo] = byte
    open(out, "wb").write(img)
    print(f"{out}: {len(img)} bytes")


main()
