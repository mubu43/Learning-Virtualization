# Makefile for the CHIP-8 emulator (Stage 3).
#
# Requires a C++ compiler and SDL2 development headers:
#   sudo apt-get install build-essential libsdl2-dev
#
# On a bare-minimum WSL image these are usually NOT installed; this project is
# provided as source to study. Do not expect it to build without SDL2.
#
#   make           # build ./chip8
#   make clean

CXX      ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O2
# Prefer pkg-config for SDL2 flags; fall back to a plain -lSDL2.
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL_LIBS   := $(shell pkg-config --libs sdl2 2>/dev/null || echo -lSDL2)

TARGET  = chip8
OBJS    = main.o chip8.o

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(SDL_LIBS)

main.o: main.cpp chip8.hpp
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -c main.cpp -o $@

chip8.o: chip8.cpp chip8.hpp
	$(CXX) $(CXXFLAGS) -c chip8.cpp -o $@

clean:
	rm -f $(TARGET) $(OBJS)
