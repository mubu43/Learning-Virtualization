# Kbuild Makefile for the ringbuf_dev kernel module (Stage 2).
#
# Building a kernel module requires the kernel headers for your RUNNING
# kernel. On a bare-minimum WSL image these are often missing — see README.md
# ("A note on WSL") for how to get a debuggable kernel. Do NOT expect this to
# build without kernel headers installed.
#
#   make            # build ringbuf_dev.ko against the running kernel
#   make user       # build the rb_test user-space helper
#   sudo make load  # insmod the module
#   sudo make unload# rmmod the module
#   make clean      # remove build artifacts

obj-m += ringbuf_dev.o

# Kernel build tree for the currently running kernel.
KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

.PHONY: all user load unload clean

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

user: rb_test
rb_test: rb_test.c
	$(CC) -std=c11 -Wall -Wextra -o $@ $<

load: all
	sudo insmod ringbuf_dev.ko
	@echo "Loaded. Check: dmesg | tail; ls -l /dev/ringbuf"

unload:
	sudo rmmod ringbuf_dev
	@echo "Unloaded. Check: dmesg | tail"

clean:
	-$(MAKE) -C $(KDIR) M=$(PWD) clean
	rm -f rb_test
