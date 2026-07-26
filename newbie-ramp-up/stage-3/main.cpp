/*
 * main.cpp - SDL2 frontend for the CHIP-8 core (Stage 3).
 *
 * Responsibilities of a frontend (host I/O backend):
 *   - create a window and scale the 64x32 framebuffer up to something visible
 *   - map host keyboard keys to the 16-key CHIP-8 hex keypad
 *   - drive timing: run the CPU at ~500 Hz, the timers at 60 Hz, redraw on
 *     draw_flag
 *   - beep while the sound timer is active
 *
 * The core (Chip8) knows nothing about SDL; this file is the only place SDL
 * appears. Swap this out for a terminal or web frontend without touching the
 * CPU — exactly how QEMU separates its CPU emulation from display backends.
 *
 * Build needs SDL2:  sudo apt-get install libsdl2-dev
 */
#include "chip8.hpp"

#include <SDL2/SDL.h>
#include <cstdio>
#include <chrono>
#include <thread>

// Host keyboard -> CHIP-8 keypad. The original keypad was:
//   1 2 3 C        mapped to        1 2 3 4
//   4 5 6 D                         Q W E R
//   7 8 9 E                         A S D F
//   A 0 B F                         Z X C V
static const SDL_Scancode kKeymap[16] = {
    SDL_SCANCODE_X, // 0
    SDL_SCANCODE_1, // 1
    SDL_SCANCODE_2, // 2
    SDL_SCANCODE_3, // 3
    SDL_SCANCODE_Q, // 4
    SDL_SCANCODE_W, // 5
    SDL_SCANCODE_E, // 6
    SDL_SCANCODE_A, // 7
    SDL_SCANCODE_S, // 8
    SDL_SCANCODE_D, // 9
    SDL_SCANCODE_Z, // A
    SDL_SCANCODE_C, // B
    SDL_SCANCODE_4, // C
    SDL_SCANCODE_R, // D
    SDL_SCANCODE_F, // E
    SDL_SCANCODE_V, // F
};

static constexpr int kScale = 12;                 // pixel magnification
static constexpr int kCyclesPerFrame = 8;         // ~480 Hz at 60 fps

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <rom-file>\n", argv[0]);
        return 2;
    }

    Chip8 cpu;
    if (!cpu.load_rom(argv[1]))
        return 1;

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window* window = SDL_CreateWindow(
        "CHIP-8", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        Chip8::kWidth * kScale, Chip8::kHeight * kScale, 0);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_Texture* texture = SDL_CreateTexture(renderer,
        SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING,
        Chip8::kWidth, Chip8::kHeight);

    uint32_t pixels[Chip8::kWidth * Chip8::kHeight];

    bool running = true;
    const auto frame = std::chrono::milliseconds(16); // ~60 Hz

    while (running) {
        auto frame_start = std::chrono::steady_clock::now();

        // --- Input --------------------------------------------------------
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE)
                running = false;
        }
        const Uint8* state = SDL_GetKeyboardState(nullptr);
        for (int i = 0; i < 16; ++i)
            cpu.keys[i] = state[kKeymap[i]] ? 1 : 0;

        // --- CPU: several instructions per rendered frame -----------------
        for (int i = 0; i < kCyclesPerFrame; ++i)
            cpu.cycle();

        // --- Timers tick once per frame (60 Hz) ---------------------------
        cpu.tick_timers();

        // --- Render if the framebuffer changed ----------------------------
        if (cpu.draw_flag) {
            cpu.draw_flag = false;
            for (int i = 0; i < Chip8::kWidth * Chip8::kHeight; ++i)
                pixels[i] = cpu.gfx[i] ? 0xFFFFFFFFu : 0x000000FFu;
            SDL_UpdateTexture(texture, nullptr, pixels,
                              Chip8::kWidth * sizeof(uint32_t));
            SDL_RenderClear(renderer);
            SDL_RenderCopy(renderer, texture, nullptr, nullptr);
            SDL_RenderPresent(renderer);
        }

        // --- Frame pacing -------------------------------------------------
        auto elapsed = std::chrono::steady_clock::now() - frame_start;
        if (elapsed < frame)
            std::this_thread::sleep_for(frame - elapsed);
    }

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
