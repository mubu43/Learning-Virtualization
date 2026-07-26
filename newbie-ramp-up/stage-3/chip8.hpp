/*
 * chip8.hpp - core of a CHIP-8 virtual machine (Stage 3).
 * ---------------------------------------------------------------------------
 * CHIP-8 is a tiny 1970s virtual machine. Emulating it teaches the exact
 * fetch-decode-execute loop that real CPUs (and QEMU/KVM) implement:
 *
 *   - 4 KB of addressable memory
 *   - 16 general 8-bit registers V0..VF (VF doubles as a flag register)
 *   - a 16-bit index register I and a 16-bit program counter PC
 *   - a call stack for subroutines
 *   - two 60 Hz timers (delay + sound)
 *   - a 64x32 monochrome framebuffer drawn with XOR sprites
 *   - a 16-key hex keypad
 *
 * This header declares the machine; chip8.cpp implements every opcode.
 * The core is intentionally FRONTEND-AGNOSTIC: it knows nothing about SDL.
 * The frontend (main.cpp) reads `gfx`/`draw_flag` to render and writes
 * `keys[]` for input. This separation mirrors how a real emulator isolates
 * the CPU core from the host I/O backend.
 */
#ifndef CHIP8_HPP
#define CHIP8_HPP

#include <cstdint>
#include <string>
#include <array>

class Chip8 {
public:
    // Display geometry (CHIP-8 is fixed at 64x32 monochrome pixels).
    static constexpr int kWidth  = 64;
    static constexpr int kHeight = 32;

    Chip8();

    // Reset all state and load fontset. Called by the constructor.
    void reset();

    // Load a ROM image from disk into memory at 0x200. Returns false on error.
    bool load_rom(const std::string& path);

    // Execute exactly one fetch-decode-execute cycle (one opcode).
    void cycle();

    // Decrement the 60 Hz delay/sound timers. Call this at 60 Hz, decoupled
    // from the CPU cycle rate.
    void tick_timers();

    // ---- Frontend interface ------------------------------------------------
    // True when the framebuffer changed and should be redrawn. Frontend
    // clears it after presenting.
    bool draw_flag = false;

    // 64*32 framebuffer, one byte per pixel (0 = off, 1 = on).
    std::array<uint8_t, kWidth * kHeight> gfx{};

    // 16-key hex keypad state (0 = up, 1 = down). Frontend writes this.
    std::array<uint8_t, 16> keys{};

    // True while the sound timer is non-zero (frontend should beep).
    bool sound_active() const { return sound_timer > 0; }

private:
    // ---- Machine state -----------------------------------------------------
    std::array<uint8_t, 4096> memory{}; // 4 KB address space
    std::array<uint8_t, 16>   V{};      // registers V0..VF
    uint16_t I  = 0;                    // index register
    uint16_t pc = 0x200;                // program counter (ROMs start at 0x200)

    std::array<uint16_t, 16> stack{};   // call stack
    uint8_t  sp = 0;                    // stack pointer

    uint8_t delay_timer = 0;
    uint8_t sound_timer = 0;

    uint16_t opcode = 0;                // current instruction

    // Decode helpers pull common bit-fields out of `opcode`.
    void execute(uint16_t op);
    void op_0x0(uint16_t op);
    void op_0x8(uint16_t op);   // ALU group (arithmetic/logic)
    void op_0xE(uint16_t op);   // key-based skips
    void op_0xF(uint16_t op);   // timers, BCD, memory, key wait
    void draw_sprite(uint8_t x, uint8_t y, uint8_t height);
};

#endif // CHIP8_HPP
