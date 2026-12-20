"""bin2h.py entrada.bin nombre salida.h -- incrusta un binario como array C."""
import sys

src, name, dst = sys.argv[1:4]
data = open(src, "rb").read()
with open(dst, "w") as f:
    f.write(f"static const unsigned {name}_len = {len(data)};\n")
    f.write(f"static const unsigned char {name}[] __attribute__((aligned(4))) = {{\n")
    for i in range(0, len(data), 16):
        f.write(" " + ",".join(str(b) for b in data[i:i + 16]) + ",\n")
    f.write("};\n")
