/*
 * chip8.cpp - CHIP-8 CPU core implementation (Stage 3).
 *
 * The heart of any emulator is the fetch-decode-execute loop in cycle().
 * Each opcode is 2 bytes, big-endian. We decode by the top nibble, then
 * dispatch sub-groups (0x0, 0x8, 0xE, 0xF) to helper functions.
 *
 * Opcode field naming convention (matches the classic Cowgod reference):
 *   NNN  = lowest 12 bits (address)
 *   NN   = lowest 8 bits  (byte constant)
 *   N    = lowest 4 bits  (nibble)
 *   X    = second nibble  (register index Vx)
 *   Y    = third nibble   (register index Vy)
 */
#include "chip8.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <random>

// The built-in 4x5 hexadecimal font. Each character is 5 bytes; the high
// nibble of each byte draws the sprite row. Loaded at 0x50 by convention.
static const std::array<uint8_t, 80> kFontset = {{
    0xF0, 0x90, 0x90, 0x90, 0xF0, // 0
    0x20, 0x60, 0x20, 0x20, 0x70, // 1
    0xF0, 0x10, 0xF0, 0x80, 0xF0, // 2
    0xF0, 0x10, 0xF0, 0x10, 0xF0, // 3
    0x90, 0x90, 0xF0, 0x10, 0x10, // 4
    0xF0, 0x80, 0xF0, 0x10, 0xF0, // 5
    0xF0, 0x80, 0xF0, 0x90, 0xF0, // 6
    0xF0, 0x10, 0x20, 0x40, 0x40, // 7
    0xF0, 0x90, 0xF0, 0x90, 0xF0, // 8
    0xF0, 0x90, 0xF0, 0x10, 0xF0, // 9
    0xF0, 0x90, 0xF0, 0x90, 0x90, // A
    0xE0, 0x90, 0xE0, 0x90, 0xE0, // B
    0xF0, 0x80, 0x80, 0x80, 0xF0, // C
    0xE0, 0x90, 0x90, 0x90, 0xE0, // D
    0xF0, 0x80, 0xF0, 0x80, 0xF0, // E
    0xF0, 0x80, 0xF0, 0x80, 0x80, // F
}};

// A small PRNG for the Cxkk (random) opcode.
static std::mt19937 rng{std::random_device{}()};
static std::uniform_int_distribution<int> byte_dist(0, 255);

Chip8::Chip8() { reset(); }

void Chip8::reset()
{
    memory.fill(0);
    V.fill(0);
    gfx.fill(0);
    keys.fill(0);
    stack.fill(0);
    I = 0;
    pc = 0x200;          // programs are loaded here
    sp = 0;
    delay_timer = 0;
    sound_timer = 0;
    opcode = 0;
    draw_flag = true;    // clear the screen on first frame

    // Copy the fontset into 0x50..0x9F.
    std::memcpy(memory.data() + 0x50, kFontset.data(), kFontset.size());
}

bool Chip8::load_rom(const std::string& path)
{
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        std::fprintf(stderr, "chip8: cannot open ROM '%s'\n", path.c_str());
        return false;
    }
    std::streamsize size = f.tellg();
    f.seekg(0, std::ios::beg);

    // Memory from 0x200 to 0xFFF is available for the program.
    if (size <= 0 || size > (4096 - 0x200)) {
        std::fprintf(stderr, "chip8: ROM size %ld out of range\n", (long)size);
        return false;
    }
    if (!f.read(reinterpret_cast<char*>(memory.data() + 0x200), size)) {
        std::fprintf(stderr, "chip8: failed reading ROM\n");
        return false;
    }
    std::printf("chip8: loaded %ld bytes from '%s'\n", (long)size, path.c_str());
    return true;
}

void Chip8::cycle()
{
    // FETCH: two bytes, big-endian, at PC.
    opcode = (memory[pc] << 8) | memory[pc + 1];
    pc += 2;                    // advance early; jumps overwrite pc anyway
    // DECODE + EXECUTE:
    execute(opcode);
}

void Chip8::tick_timers()
{
    if (delay_timer > 0) --delay_timer;
    if (sound_timer > 0) --sound_timer;
}

// XOR a sprite onto the framebuffer. Sets VF=1 if any lit pixel is erased
// (collision detection) — the defining feature of CHIP-8 graphics.
void Chip8::draw_sprite(uint8_t x, uint8_t y, uint8_t height)
{
    V[0xF] = 0;
    for (int row = 0; row < height; ++row) {
        uint8_t sprite_byte = memory[I + row];
        for (int col = 0; col < 8; ++col) {
            if ((sprite_byte & (0x80 >> col)) == 0)
                continue;                       // this sprite pixel is off
            int px = (x + col) % kWidth;        // wrap around edges
            int py = (y + row) % kHeight;
            int idx = py * kWidth + px;
            if (gfx[idx] == 1)
                V[0xF] = 1;                     // collision
            gfx[idx] ^= 1;                      // XOR draw
        }
    }
    draw_flag = true;
}

void Chip8::execute(uint16_t op)
{
    const uint16_t nnn = op & 0x0FFF;
    const uint8_t  nn  = op & 0x00FF;
    const uint8_t  n   = op & 0x000F;
    const uint8_t  x   = (op & 0x0F00) >> 8;
    const uint8_t  y   = (op & 0x00F0) >> 4;

    switch (op & 0xF000) {
    case 0x0000: op_0x0(op); break;
    case 0x1000: pc = nnn; break;                       // 1NNN: jump
    case 0x2000: stack[sp++] = pc; pc = nnn; break;     // 2NNN: call
    case 0x3000: if (V[x] == nn) pc += 2; break;        // 3XNN: skip if Vx==NN
    case 0x4000: if (V[x] != nn) pc += 2; break;        // 4XNN: skip if Vx!=NN
    case 0x5000: if (V[x] == V[y]) pc += 2; break;      // 5XY0: skip if Vx==Vy
    case 0x6000: V[x] = nn; break;                      // 6XNN: Vx = NN
    case 0x7000: V[x] += nn; break;                     // 7XNN: Vx += NN
    case 0x8000: op_0x8(op); break;                     // ALU group
    case 0x9000: if (V[x] != V[y]) pc += 2; break;      // 9XY0: skip if Vx!=Vy
    case 0xA000: I = nnn; break;                        // ANNN: I = NNN
    case 0xB000: pc = nnn + V[0]; break;                // BNNN: jump V0+NNN
    case 0xC000: V[x] = byte_dist(rng) & nn; break;     // CXNN: Vx = rand & NN
    case 0xD000: draw_sprite(V[x], V[y], n); break;     // DXYN: draw sprite
    case 0xE000: op_0xE(op); break;                     // key skips
    case 0xF000: op_0xF(op); break;                     // misc group
    default:
        std::fprintf(stderr, "chip8: unknown opcode 0x%04X\n", op);
        break;
    }
}

void Chip8::op_0x0(uint16_t op)
{
    switch (op & 0x00FF) {
    case 0x00E0:                        // 00E0: clear screen
        gfx.fill(0);
        draw_flag = true;
        break;
    case 0x00EE:                        // 00EE: return from subroutine
        pc = stack[--sp];
        break;
    default:
        // 0NNN (call machine code routine) is intentionally unsupported.
        std::fprintf(stderr, "chip8: ignoring 0NNN opcode 0x%04X\n", op);
        break;
    }
}

void Chip8::op_0x8(uint16_t op)
{
    const uint8_t x = (op & 0x0F00) >> 8;
    const uint8_t y = (op & 0x00F0) >> 4;

    switch (op & 0x000F) {
    case 0x0: V[x] = V[y]; break;                       // 8XY0: Vx = Vy
    case 0x1: V[x] |= V[y]; break;                      // 8XY1: OR
    case 0x2: V[x] &= V[y]; break;                      // 8XY2: AND
    case 0x3: V[x] ^= V[y]; break;                      // 8XY3: XOR
    case 0x4: {                                         // 8XY4: add, VF=carry
        uint16_t sum = V[x] + V[y];
        V[0xF] = (sum > 0xFF) ? 1 : 0;
        V[x] = sum & 0xFF;
        break;
    }
    case 0x5:                                           // 8XY5: sub, VF=!borrow
        V[0xF] = (V[x] >= V[y]) ? 1 : 0;
        V[x] = V[x] - V[y];
        break;
    case 0x6:                                           // 8XY6: shift right
        V[0xF] = V[x] & 0x1;
        V[x] >>= 1;
        break;
    case 0x7:                                           // 8XY7: Vy-Vx, VF=!borrow
        V[0xF] = (V[y] >= V[x]) ? 1 : 0;
        V[x] = V[y] - V[x];
        break;
    case 0xE:                                           // 8XYE: shift left
        V[0xF] = (V[x] & 0x80) >> 7;
        V[x] <<= 1;
        break;
    default:
        std::fprintf(stderr, "chip8: unknown 8-group opcode 0x%04X\n", op);
        break;
    }
}

void Chip8::op_0xE(uint16_t op)
{
    const uint8_t x = (op & 0x0F00) >> 8;
    switch (op & 0x00FF) {
    case 0x9E: if (keys[V[x] & 0xF]) pc += 2; break;    // EX9E: skip if key down
    case 0xA1: if (!keys[V[x] & 0xF]) pc += 2; break;   // EXA1: skip if key up
    default:
        std::fprintf(stderr, "chip8: unknown E-group opcode 0x%04X\n", op);
        break;
    }
}

void Chip8::op_0xF(uint16_t op)
{
    const uint8_t x = (op & 0x0F00) >> 8;
    switch (op & 0x00FF) {
    case 0x07: V[x] = delay_timer; break;               // FX07: Vx = delay
    case 0x0A: {                                        // FX0A: wait for key
        bool pressed = false;
        for (uint8_t i = 0; i < 16; ++i) {
            if (keys[i]) { V[x] = i; pressed = true; break; }
        }
        if (!pressed) pc -= 2;      // re-execute this instruction (blocking)
        break;
    }
    case 0x15: delay_timer = V[x]; break;               // FX15: delay = Vx
    case 0x18: sound_timer = V[x]; break;               // FX18: sound = Vx
    case 0x1E: I += V[x]; break;                        // FX1E: I += Vx
    case 0x29: I = 0x50 + (V[x] & 0xF) * 5; break;      // FX29: I = font(Vx)
    case 0x33:                                          // FX33: BCD of Vx
        memory[I]     = V[x] / 100;
        memory[I + 1] = (V[x] / 10) % 10;
        memory[I + 2] = V[x] % 10;
        break;
    case 0x55:                                          // FX55: dump V0..Vx
        for (uint8_t i = 0; i <= x; ++i) memory[I + i] = V[i];
        break;
    case 0x65:                                          // FX65: load V0..Vx
        for (uint8_t i = 0; i <= x; ++i) V[i] = memory[I + i];
        break;
    default:
        std::fprintf(stderr, "chip8: unknown F-group opcode 0x%04X\n", op);
        break;
    }
}
