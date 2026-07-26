# Makefile for msh — the Stage 1 mini shell.
#
# Usage:
#   make          # build ./msh
#   make debug    # build with -g -O0 for gdb
#   make clean    # remove build artifacts
#
# NOTE: This machine may be a bare-minimum WSL install without a full
# toolchain. If `make` fails with "cc: command not found", install build
# tools first:  sudo apt-get install build-essential

CC      ?= cc
CFLAGS  ?= -std=c11 -Wall -Wextra -O2
TARGET   = msh
SRC      = msh.c

.PHONY: all debug clean

all: $(TARGET)

$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $<

debug: CFLAGS = -std=c11 -Wall -Wextra -g -O0
debug: clean $(TARGET)

clean:
	rm -f $(TARGET)
