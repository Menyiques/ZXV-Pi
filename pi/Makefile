#
# ZXV-Pi -- banco del intérprete RV32 para la Raspberry Pi 3B (Circle, AArch32)
#   MSYSTEM=MINGW64 /c/msys64/usr/bin/bash -lc 'cd /c/CLAUDE/ZXV-Pi/pi && make'
#   make A64=1  -> zxvbench64.img (AArch64, Pi 3B y QEMU raspi3b); necesita
#   PATH=/c/CLAUDE/toolchains/aarch64-15.2/bin:$PATH
# Reutiliza el Circle ya compilado de Next Baremetal.
#
ifeq ($(strip $(MACHINE)),1)
ifeq ($(strip $(RPI5)),1)
# Pi 5 y Pi 500: Circle compilado con RASPPI=5 (third_party/circle64-rpi5)
CIRCLEHOME = ../third_party/circle64-rpi5
B          = build/m64-rpi5
TARGET     = zxvpi64-rpi5
else ifeq ($(strip $(RPI4)),1)
# Pi 4 y Pi 400: Circle compilado con RASPPI=4 (third_party/circle64-rpi4)
CIRCLEHOME = ../third_party/circle64-rpi4
B          = build/m64-rpi4
TARGET     = zxvpi64-rpi4
else
CIRCLEHOME = ../third_party/circle64
B          = build/m64
TARGET     = zxvpi64
endif
else ifeq ($(strip $(A64)),1)
CIRCLEHOME = ../third_party/circle64
B          = build/a64
TARGET     = zxvbench64
else ifeq ($(strip $(QEMU)),1)
CIRCLEHOME = ../third_party/circle-qemu
B          = build/qemu
TARGET     = zxvbench-qemu
else
CIRCLEHOME = ../third_party/circle
B          = build/pi3
TARGET     = zxvbench
endif
CORE       = ../core
CHECK_DEPS = 0

SND        = ../third_party/zxv_sdk/sound
ifeq ($(strip $(MACHINE)),1)
OBJS       = $(B)/zxvpi.o $(B)/fs_fatfs.o $(B)/zxv_fs.o $(B)/zxv_romdisk.o $(B)/rv32.o $(B)/jit_a64.o $(B)/zxv_machine.o $(B)/zxv_keymap.o \
             $(B)/sndsynth.o $(B)/aysynth.o $(B)/smpsynth.o
LIBS       = $(CIRCLEHOME)/addon/wlan/hostap/wpa_supplicant/libwpa_supplicant.a \
             $(CIRCLEHOME)/addon/wlan/libwlan.a \
             $(CIRCLEHOME)/addon/fatfs/libfatfs.a $(CIRCLEHOME)/addon/SDCard/libsdcard.a \
             $(CIRCLEHOME)/lib/usb/libusb.a $(CIRCLEHOME)/lib/input/libinput.a \
             $(CIRCLEHOME)/lib/net/libnet.a $(CIRCLEHOME)/lib/sched/libsched.a $(CIRCLEHOME)/lib/fs/libfs.a $(CIRCLEHOME)/lib/sound/libsound.a \
             $(CIRCLEHOME)/lib/libcircle.a
else
OBJS       = $(B)/kernel.o $(B)/rv32.o $(B)/jit_a64.o
LIBS       = $(CIRCLEHOME)/lib/libcircle.a
endif
EXTRACLEAN = -r build

# NOUSB=1: sin USB, solo para probar en QEMU raspi4b (no emula el PCIe de la Pi 4)
ifeq ($(strip $(NOUSB)),1)
DEFINE    += -DZXV_NOUSB
endif
ifeq ($(strip $(TRACE)),1)
DEFINE    += -DZXV_TRACE
endif

include $(CIRCLEHOME)/Rules.mk

GCCINC       := $(shell $(CC) -print-file-name=include)
EXTRAINCLUDE += -isystem "$(GCCINC)" -I $(CORE) -I $(B)

$(B):
	@mkdir -p $@

$(B)/coremark_bin.h: ../bench/out/coremark.bin | $(B)
	@echo "  GEN   $@"
	@python -I tools/bin2h.py $< coremark_bin $@

$(B)/isatest_bin.h: ../bench/out/isatest.bin | $(B)
	@echo "  GEN   $@"
	@python -I tools/bin2h.py $< isatest_bin $@

$(B)/jit_a64.o: $(CORE)/jit_a64.c $(CORE)/jit_a64.h $(CORE)/rv32_ops.h $(CORE)/rv32.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/rv32.o: $(CORE)/rv32.c $(CORE)/rv32.h $(CORE)/rv32_ops.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O3 -c -o $@ $<

$(B)/kernel.o: kernel.cpp $(CORE)/rv32.h $(CORE)/jit_a64.h $(B)/coremark_bin.h $(B)/isatest_bin.h Makefile | $(B)
	@echo "  CPP   $@"
	@$(CPP) $(CPPFLAGS) -I $(CIRCLEHOME)/addon -c -o $@ $<

$(B)/demo_bin.h: ../guest/out/demo.bin | $(B)
	@echo "  GEN   $@"
	@python -I tools/bin2h.py $< demo_bin $@

$(B)/zxv_machine.o: $(CORE)/zxv_machine.c $(CORE)/zxv_machine.h $(CORE)/rv32.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/zxv_keymap.o: $(CORE)/zxv_keymap.c $(CORE)/zxv_keymap.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/%.o: $(SND)/%.c | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/fstest_bin.h: ../guest/out/fstest.bin | $(B)
	@echo "  GEN   $@"
	@python -I tools/bin2h.py $< fstest_bin $@

$(B)/zxv_romdisk.o: $(CORE)/zxv_romdisk.c $(CORE)/zxv_romdisk.h $(CORE)/zxv_fs.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/zxv_fs.o: $(CORE)/zxv_fs.c $(CORE)/zxv_fs.h $(CORE)/zxv_romdisk.h $(CORE)/zxv_machine.h $(CORE)/rv32.h Makefile | $(B)
	@echo "  CC    $@"
	@$(CC) $(CFLAGS) $(C_STANDARD) -O2 -c -o $@ $<

$(B)/fs_fatfs.o: fs_fatfs.cpp fs_fatfs.h $(CORE)/zxv_fs.h Makefile | $(B)
	@echo "  CPP   $@"
	@$(CPP) $(CPPFLAGS) -I $(CIRCLEHOME)/addon -c -o $@ $<

$(B)/zxvpi.o: zxvpi.cpp fs_fatfs.h $(CORE)/zxv_machine.h $(CORE)/rv32.h $(CORE)/zxv_fs.h $(CORE)/jit_a64.h $(B)/demo_bin.h $(B)/fstest_bin.h Makefile | $(B)
	@echo "  CPP   $@"
	@$(CPP) $(CPPFLAGS) -I $(CIRCLEHOME)/addon -c -o $@ $<
