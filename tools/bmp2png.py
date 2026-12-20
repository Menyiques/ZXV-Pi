"""bmp2png.py entrada.bmp salida.png -- BMP de 32 bits (de abajo arriba) a PNG."""
import struct, sys, zlib
d = open(sys.argv[1], "rb").read()
off = struct.unpack_from("<I", d, 10)[0]
w, h = struct.unpack_from("<ii", d, 18)
rows = []
for y in range(abs(h)):
    sy = abs(h) - 1 - y if h > 0 else y
    r = d[off + sy * w * 4: off + (sy + 1) * w * 4]
    rows.append(b"\0" + b"".join(bytes((r[i+2], r[i+1], r[i])) for i in range(0, len(r), 4)))
def chunk(t, b): return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, abs(h), 8, 2, 0, 0, 0)) \
    + chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b"")
open(sys.argv[2], "wb").write(png)
