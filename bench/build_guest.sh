#!/bin/sh
# Compila CoreMark para el perfil ZX-V -> out/coremark$SUF.bin (carga en 0x2003_4000)
set -e
export PATH=/c/msys64/mingw64/bin:$PATH
cd "$(dirname "$0")"
mkdir -p out
MARCH=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp
OPT="${OPT:--O2}"
FLAGS="$OPT -march=$MARCH -mabi=ilp32 -ffreestanding -fno-builtin-printf"
DEFS="-DHAS_FLOAT=0 -DHAS_TIME_H=0 -DUSE_CLOCK=0 -DHAS_STDIO=0 -DHAS_PRINTF=0 \
 -DMAIN_HAS_NOARGC=1 -DPERFORMANCE_RUN=1 -DITERATIONS=0 -DMEM_METHOD=MEM_STACK \
 -DCLOCKS_PER_SEC=1000000 -DFLAGS_STR=\"-O2_zxv_profile\""
CM=coremark
riscv64-unknown-elf-gcc $FLAGS $DEFS -Izxvport -I$CM -include zxvport/zxvsvc.h \
  -nostdlib -nostartfiles -T zxvport/link.ld -Wl,--gc-sections \
  zxvport/crt0.S zxvport/core_portme.c zxvport/ee_printf.c \
  $CM/core_list_join.c $CM/core_main.c $CM/core_matrix.c $CM/core_state.c $CM/core_util.c \
  -lc -lgcc -o out/coremark$SUF.elf
riscv64-unknown-elf-objcopy -O binary out/coremark$SUF.elf out/coremark$SUF.bin
riscv64-unknown-elf-size out/coremark$SUF.elf

# prueba de instrucciones (referencia para el JIT)
riscv64-unknown-elf-gcc -O2 -march=$MARCH -mabi=ilp32 -ffreestanding -Izxvport \
  -nostdlib -nostartfiles -T zxvport/link.ld -Wl,--gc-sections \
  zxvport/crt0.S isatest.c -lgcc -o out/isatest.elf
riscv64-unknown-elf-objcopy -O binary out/isatest.elf out/isatest.bin
