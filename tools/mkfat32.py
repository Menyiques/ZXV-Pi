"""mkfat32.py imagen.img MB [FICHERO...] -- una imagen FAT32 sin particiones (para
QEMU), con esos ficheros en la raíz (nombres 8.3). Un fichero escrito como
CARPETA:fichero va en esa carpeta (un nivel, hasta 14 entradas por carpeta)."""
import struct
import sys

path, mb = sys.argv[1], int(sys.argv[2])
total = mb * 1024 * 1024 // 512
res, nfats, spc = 32, 2, 1
fatsz = 1
while True:
    clusters = (total - res - nfats * fatsz) // spc
    need = (clusters + 2) * 4 // 512 + 1
    if need <= fatsz:
        break
    fatsz = need

bs = bytearray(512)
bs[0:3] = b"\xEB\x58\x90"
bs[3:11] = b"MSWIN4.1"
struct.pack_into("<HBHBHHBHHHII", bs, 11, 512, spc, res, nfats, 0, 0, 0xF8, 0, 63, 255, 0, total)
struct.pack_into("<IHHIHH", bs, 36, fatsz, 0, 0, 2, 1, 6)
struct.pack_into("<BBBI", bs, 64, 0x80, 0, 0x29, 0x5A58561)
bs[71:82] = b"ZXVPI      "
bs[82:90] = b"FAT32   "
bs[510:512] = b"\x55\xAA"

fsinfo = bytearray(512)
struct.pack_into("<I", fsinfo, 0, 0x41615252)
struct.pack_into("<III", fsinfo, 484, 0x61417272, 0xFFFFFFFF, 0xFFFFFFFF)
struct.pack_into("<I", fsinfo, 508, 0xAA550000)

img = bytearray(total * 512)
for base in (0, 6):
    img[base * 512:(base + 1) * 512] = bs
    img[(base + 1) * 512:(base + 2) * 512] = fsinfo
fat0 = struct.pack("<III", 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF)
for i in range(nfats):
    off = (res + i * fatsz) * 512
    img[off:off + 12] = fat0
data0 = res + nfats * fatsz            # primer sector de datos (cluster 2)
nextc, slot = 3, 0
fats = [bytearray(img[(res + i * fatsz) * 512:(res + (i + 1) * fatsz) * 512]) for i in range(nfats)]
dirs = {}                              # carpeta -> [cluster, siguiente entrada]
def dir_entry(name83, attr, first, size):
    ent = bytearray(32)
    ent[0:11] = name83
    ent[11] = attr
    struct.pack_into("<HH", ent, 20, first >> 16, 0)
    struct.pack_into("<HI", ent, 26, first & 0xFFFF, size)
    struct.pack_into("<HH", ent, 22, 0, (46 << 9) | (1 << 5) | 1)     # 1-1-2026
    return ent
args = []
for a in sys.argv[3:]:
    d, sep, f = a.partition(":")
    if sep and len(d) > 1:
        d = d.upper()
        if d not in dirs:
            cl = nextc; nextc += 1
            for fat in fats:
                struct.pack_into("<I", fat, cl * 4, 0x0FFFFFFF)
            off = (data0 + cl - 2) * 512
            img[off:off + 32] = dir_entry(b".          ", 0x10, cl, 0)
            img[off + 32:off + 64] = dir_entry(b"..         ", 0x10, 0, 0)
            dirs[d] = [cl, 2]
            img[data0 * 512 + slot * 32:data0 * 512 + slot * 32 + 32] = dir_entry(d[:8].ljust(8).encode() + b"   ", 0x10, cl, 0)
            slot += 1
        args.append((d, f))
    else:
        args.append((None, a))
for fdir, fpath in args:
    body = open(fpath, "rb").read()
    base = fpath.replace("\\", "/").split("/")[-1].upper()
    stem, _, ext = base.partition(".")
    name83 = stem[:8].ljust(8).encode() + ext[:3].ljust(3).encode()
    ncl = max(1, (len(body) + 511) // 512)
    first = nextc
    for k in range(ncl):
        cl = first + k
        val = 0x0FFFFFFF if k == ncl - 1 else cl + 1
        for fat in fats:
            struct.pack_into("<I", fat, cl * 4, val)
        off = (data0 + cl - 2) * 512
        img[off:off + 512] = body[k * 512:(k + 1) * 512].ljust(512, b"\0")
    nextc += ncl
    orig = fpath.replace("\\", "/").split("/")[-1]
    if len(stem) > 8 or len(ext) > 3 or orig != base:      # nombre largo: entradas LFN
        name83 = (stem[:6] + "~1").ljust(8).encode() + ext[:3].ljust(3).encode()
        csum = 0
        for b in name83:
            csum = (((csum & 1) << 7) + (csum >> 1) + b) & 0xFF
        u = [ord(ch) for ch in orig] + [0]
        u += [0xFFFF] * (-len(u) % 13)
        parts = [u[i:i + 13] for i in range(0, len(u), 13)]
        for k in range(len(parts), 0, -1):
            l = bytearray(32)
            l[0] = k | (0x40 if k == len(parts) else 0)
            l[11] = 0x0F
            l[13] = csum
            c = parts[k - 1]
            for j, pos in enumerate(list(range(1, 11, 2)) + list(range(14, 26, 2)) + list(range(28, 32, 2))):
                struct.pack_into("<H", l, pos, c[j])
            if fdir:
                off = (data0 + dirs[fdir][0] - 2) * 512 + dirs[fdir][1] * 32; dirs[fdir][1] += 1
            else:
                off = data0 * 512 + slot * 32; slot += 1
            img[off:off + 32] = l
    ent = dir_entry(name83, 0x20, first, len(body))
    if fdir:
        assert dirs[fdir][1] < 16, "demasiadas entradas en la carpeta"
        off = (data0 + dirs[fdir][0] - 2) * 512 + dirs[fdir][1] * 32; dirs[fdir][1] += 1
    else:
        off = data0 * 512 + slot * 32; slot += 1
    img[off:off + 32] = ent
for i, fat in enumerate(fats):
    img[(res + i * fatsz) * 512:(res + (i + 1) * fatsz) * 512] = fat
open(path, "wb").write(img)
print(f"{path}: {mb} MB, {clusters} clusters, FAT de {fatsz} sectores")
