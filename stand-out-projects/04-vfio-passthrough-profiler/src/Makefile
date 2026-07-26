# Makefile for the latency benchmark utility (project #4).
#
#   make          # build ./latency_bench
#   make clean

CC     ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
TARGET  = latency_bench

.PHONY: all clean
all: $(TARGET)

$(TARGET): latency_bench.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(TARGET)
