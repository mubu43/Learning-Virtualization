# Stage 3 — A CHIP-8 Emulator: Building Hardware in Software

> Part of the virtualization ramp-up. Now that you know how software talks to
> hardware (Stage 2), you build the **hardware itself** — a complete virtual
> CPU + memory + display + input — in software. This is the beginner-friendly
> stepping stone to understanding how QEMU emulates a machine.

---

## 1. Objective

Emulate the **CHIP-8**, a tiny 1970s virtual machine, faithfully enough to run
its classic ROMs (PONG, TETRIS, INVADERS, etc.). You will implement:

- A **fetch-decode-execute** CPU loop (all 35 opcodes).
- **4 KB of memory**, 16 registers (`V0`–`VF`), an index register `I`, a
  program counter `PC`, and a call stack.
- A **64×32 monochrome framebuffer** drawn with XOR sprites and collision
  detection.
- A **16-key hex keypad** and two **60 Hz timers** (delay + sound).
- An **SDL2 frontend** for window, keyboard, and beep — cleanly separated from
  the CPU core.

---

## 2. Why this matters for virtualization

An emulator and a hypervisor answer the same question — "how do I run a guest
program on hardware it wasn't written for?" — with two different strategies:

| CHIP-8 emulator (this project) | QEMU / KVM                                    |
|--------------------------------|-----------------------------------------------|
| Software fetch-decode-execute  | TCG (software JIT) *or* KVM (real CPU exec)   |
| `memory[4096]` array           | Guest physical RAM mapped for the VM          |
| Opcode `switch` dispatch       | Instruction decoder / translation block       |
| `draw_sprite`, keypad          | Emulated device models (VGA, keyboard)        |
| Timers ticked by the host loop | Timer devices + interrupt injection           |
| Core decoupled from SDL        | CPU core decoupled from device backends       |

Once you have hand-written a decode loop, the phrase "QEMU translates guest
instructions" stops being magic. Stage 4 then replaces *your* decode loop with
the **real CPU** via KVM — but the surrounding structure is identical.

---

## 3. Architecture

```
        +------------------------------------------------------+
        |                     main.cpp (SDL2)                   |
        |  window | keyboard -> keys[] | 60Hz loop | beep       |
        +------------------------------------------------------+
              |  reads gfx[] + draw_flag        ^ writes keys[]
              v                                 |
        +------------------------------------------------------+
        |                    Chip8 core (chip8.cpp)             |
        |                                                       |
        |   cycle():  FETCH  -> memory[pc], pc+=2               |
        |             DECODE -> switch(op & 0xF000)             |
        |             EXECUTE-> op handler mutates state        |
        |                                                       |
        |   state: memory[4096], V[16], I, pc, stack[16], sp,   |
        |          delay_timer, sound_timer, gfx[64*32], keys[] |
        +------------------------------------------------------+
```

### Module responsibilities

- **`chip8.hpp` / `chip8.cpp` — the CPU core.** Owns all machine state and
  implements every opcode. It exposes a tiny, frontend-agnostic surface:
  `load_rom`, `cycle`, `tick_timers`, the `gfx`/`draw_flag` outputs, and the
  `keys[]` input. It never mentions SDL.
- **`main.cpp` — the host I/O backend (frontend).** The only file that touches
  SDL2. It creates the window, translates host keys into the hex keypad,
  drives timing, renders `gfx` when `draw_flag` is set, and beeps while the
  sound timer runs.

### Memory map (the classic CHIP-8 layout)

```
0x000 - 0x04F   reserved (originally the interpreter itself)
0x050 - 0x09F   built-in 4x5 hex font (digits 0-F)
0x200 - 0xFFF   program ROM + working RAM  <-- PC starts at 0x200
```

---

## 4. Important design decisions

1. **Core/frontend separation.** The CPU emits a framebuffer and a
   `draw_flag`; it consumes a `keys[]` array. Rendering and input live entirely
   in `main.cpp`. This is the single most important architectural choice — it
   is exactly how real emulators keep CPU emulation portable across display
   backends, and it makes the core unit-testable without a GPU.

2. **Big-endian, 2-byte opcodes; PC advances before execute.** Fetch reads
   `memory[pc] << 8 | memory[pc+1]`, then `pc += 2`. Jump/call opcodes simply
   overwrite `pc`, so advancing early is harmless and keeps the common path
   branch-free.

3. **Nibble-based dispatch.** Decode on the top nibble (`op & 0xF000`), then
   fan out the crowded `0x0/0x8/0xE/0xF` groups to helper functions. This maps
   directly onto the opcode table and stays readable.

4. **XOR drawing + `VF` collision flag.** Sprites are XORed into the
   framebuffer; if a set pixel gets turned off, `VF` is set to 1. Games rely on
   this collision bit for hit detection — get it wrong and PONG never scores.
   Pixels wrap around screen edges.

5. **Timers decoupled from CPU speed.** The CPU runs at roughly 500 Hz, but the
   delay/sound timers must decrement at exactly 60 Hz regardless. The frontend
   ticks timers once per 60 Hz frame while running several CPU cycles per frame
   (`kCyclesPerFrame`). Coupling them would make games run at the wrong speed.

6. **`FX0A` (wait-for-key) blocks by rewinding PC.** Instead of a busy loop, if
   no key is down we do `pc -= 2` so the same instruction re-executes next
   cycle — a clean way to model a blocking instruction inside a
   non-blocking host loop.

7. **Known quirks left explicit.** Shift (`8XY6/8XYE`) and load/store
   (`FX55/FX65`) have historically ambiguous behavior across CHIP-8 variants.
   This core picks one consistent interpretation and comments it, so you know
   where to tweak if a specific ROM misbehaves.

---

## 5. End-to-end walkthrough

One frame of `./chip8 PONG`:

1. **Input** — `main.cpp` polls SDL events and snapshots the keyboard into
   `cpu.keys[0..15]` via the `kKeymap` table.
2. **CPU burst** — it calls `cpu.cycle()` `kCyclesPerFrame` times. Each cycle:
   - **Fetch** the 2-byte opcode at `PC`, advance `PC`.
   - **Decode** via `switch (op & 0xF000)`.
   - **Execute**: e.g. `6XNN` sets `V[x]=NN`; `DXYN` calls `draw_sprite`,
     XORing rows of `memory[I..]` into `gfx` and setting `draw_flag`.
3. **Timers** — `cpu.tick_timers()` decrements delay/sound once (60 Hz).
4. **Render** — if `draw_flag`, convert `gfx` (0/1) into RGBA pixels, upload to
   the SDL texture, and present. Clear `draw_flag`.
5. **Beep** — while `sound_active()` the frontend can play a tone.
6. **Pace** — sleep so the loop holds ~60 fps.

The paddle you see is just `gfx` bits that a `DXYN` sprite draw flipped on;
pressing `W`/`S` toggles `keys[5]`/`keys[8]`, which an `EX9E`/`EXA1` opcode
reads to move it.

---

## 6. How the modules interact

```
main loop ──SDL_GetKeyboardState──► cpu.keys[]
   │
   ├── cpu.cycle() ×N ──► fetch memory[pc] ──► execute():
   │                          ├─ ALU/reg ops mutate V[], I, pc, stack
   │                          └─ DXYN ──► draw_sprite ──► gfx[], draw_flag, VF
   │
   ├── cpu.tick_timers() ──► delay_timer--, sound_timer--
   │
   └── if draw_flag ──► gfx[] ──► SDL texture ──► screen
       if sound_active() ──► beep
```

---

## 7. Build & run

> Requires SDL2. On Debian/Ubuntu:
> `sudo apt-get install build-essential libsdl2-dev`.
> This bare-minimum WSL box likely lacks SDL2, so treat the code as a study
> artifact unless you install the dependency.

```bash
cd newbie-ramp-up/stage-3
make                     # produces ./chip8
./chip8 path/to/rom.ch8
```

Public-domain CHIP-8 ROMs are widely available (search "chip8 roms"; the
`dmatlack/chip8` and `kripod/chip8-roms` collections are common). Controls:

```
CHIP-8 keypad          Your keyboard
 1 2 3 C                1 2 3 4
 4 5 6 D                Q W E R
 7 8 9 E                A S D F
 A 0 B F                Z X C V
 Esc = quit
```

No display? The core still runs headless if you write a small test harness
that calls `cycle()` and inspects `gfx`/registers — useful for CI.

---

## 8. How to build an emulator like this from the ground up

**Step 1 — Model the state.** Declare `memory[4096]`, `V[16]`, `I`, `pc`,
`stack[16]`, `sp`, the timers, `gfx[64*32]`, and `keys[16]`. `reset()` zeroes
everything, sets `pc=0x200`, and copies the fontset to `0x50`.

**Step 2 — Load a ROM.** Read the file into `memory` starting at `0x200`.
Validate size. You now have bytes to interpret.

**Step 3 — The fetch-decode-execute skeleton.** Write `cycle()`: fetch the
2-byte opcode, `pc += 2`, and `switch` on the top nibble with every case
stubbed to a log line. Run it and watch opcodes stream by — proof the fetch
loop works before any opcode is real.

**Step 4 — Implement opcodes in dependency order.**
Start with the ones every ROM needs:
`00E0` (clear), `1NNN` (jump), `6XNN`/`7XNN` (load/add const), `ANNN`
(set I), `DXYN` (draw). With just these you can already render a static sprite.
Then add control flow: `2NNN`/`00EE` (call/return), the skip family
(`3/4/5/9XY0`), then the `8XY_` ALU group, then `FX__` (timers, BCD, memory,
key wait), and finally `EX9E/EXA1` (key skips).

**Step 5 — Drawing + collision.** Implement `draw_sprite`: XOR each sprite bit
into `gfx`, set `VF` on collision, wrap at edges, set `draw_flag`. Test with a
ROM that just draws (the IBM logo ROM is the traditional "hello world").

**Step 6 — The frontend.** Only now add SDL: window, scale `gfx` up, map keys,
present on `draw_flag`. Keep it in a separate file so the core stays pure.

**Step 7 — Timing.** Run ~8–10 cycles per 60 Hz frame; tick timers once per
frame. Tune `kCyclesPerFrame` until games feel right.

**Step 8 — Debug with a disassembler.** Print each executed opcode with its
mnemonic and register dump. Most emulator bugs are a single mis-decoded
opcode; a trace log finds them fast.

**Testing checklist**
- IBM logo ROM renders → fetch/draw correct.
- A `corax`/`opcode-test` ROM passes → arithmetic and flags correct.
- PONG is playable → input, timers, and collision all correct.

---

## 9. Files

| File         | Purpose                                             |
|--------------|-----------------------------------------------------|
| `chip8.hpp`  | Declares the `Chip8` machine (state + interface).   |
| `chip8.cpp`  | CPU core: fetch-decode-execute and all 35 opcodes.  |
| `main.cpp`   | SDL2 frontend: window, keyboard, timing, rendering. |
| `Makefile`   | Build rules (`make`, `make clean`).                 |
| `README.md`  | This document.                                      |

---

## 10. Further reading

- Cowgod's *CHIP-8 Technical Reference* (the definitive opcode table).
- Tobias V. Langhoff, *Guide to making a CHIP-8 emulator* (excellent modern
  walkthrough with quirk explanations).
- Matthew Mikolay, *Mastering CHIP-8*.
