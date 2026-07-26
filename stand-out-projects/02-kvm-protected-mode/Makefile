# Makefile for lm_kvm — the long-mode KVM hypervisor (project #2).
#
# Compiles anywhere with Linux headers; RUNNING requires /dev/kvm.
#
#   make          # build ./lm_kvm
#   make debug    # -g -O0 for gdb
#   make guest    # re-assemble guest64.asm (needs nasm) and dump bytes
#   make clean

CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -O2
TARGET   = lm_kvm
SRC      = lm_kvm.c

.PHONY: all debug guest clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $<

debug: CFLAGS = -std=c11 -Wall -Wextra -g -O0
debug: clean $(TARGET)

guest: guest64.asm
	nasm -f bin guest64.asm -o guest64.bin
	@echo "Guest bytes:"; xxd -i guest64.bin

clean:
	rm -f $(TARGET) guest64.bin
