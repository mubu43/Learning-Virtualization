# Kbuild Makefile for the crypto_accel Linux driver (project #1).
#
# Requires kernel headers for the guest kernel you will insmod this into.
# Build it INSIDE the guest VM that runs on your patched QEMU.
#
#   make            # build crypto_accel_drv.ko
#   make user       # build ./ca_test
#   sudo make load  # insmod
#   sudo make unload# rmmod
#   make clean

obj-m += crypto_accel_drv.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

.PHONY: all user load unload clean

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

user: ca_test
ca_test: ca_test.c
	$(CC) -std=c11 -Wall -Wextra -o $@ $<

load: all
	sudo insmod crypto_accel_drv.ko
	@echo "Loaded. Check: dmesg | tail; lspci -d 1234:ca01 -v; ls -l /dev/crypto_accel"

unload:
	sudo rmmod crypto_accel_drv

clean:
	-$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f ca_test
