# Makefile for tiny_kvm — the Stage 4 minimalist hypervisor.
#
# Only needs a C compiler and the Linux KVM headers (linux/kvm.h), which ship
# with the standard libc headers on any Linux dev box.
#
# To actually RUN it you need:
#   - hardware virtualization (Intel VT-x / AMD-V) enabled in firmware
#   - the kvm module loaded and /dev/kvm accessible (add yourself to the
#     `kvm` group, or run with sudo)
# On a bare-minimum/nested WSL setup /dev/kvm may be absent; the program will
# report that cleanly. It still COMPILES anywhere with Linux headers.
#
#   make          # build ./tiny_kvm
#   make debug    # build with -g -O0
#   make guest    # (optional) re-assemble guest.asm -> guest.bin (needs nasm)
#   make clean

CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -O2
TARGET   = tiny_kvm
SRC      = tiny_kvm.c

.PHONY: all debug guest clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $<

debug: CFLAGS = -std=c11 -Wall -Wextra -g -O0
debug: clean $(TARGET)

guest: guest.asm
	nasm -f bin guest.asm -o guest.bin
	@echo "Raw guest bytes:"; xxd -i guest.bin

clean:
	rm -f $(TARGET) guest.bin
