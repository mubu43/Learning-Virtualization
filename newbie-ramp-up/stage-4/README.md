# Stage 4 — `tiny_kvm`: A Minimalist KVM Hypervisor

> The capstone of the ramp-up — the "Billion-Instruction Challenge." Instead of
> emulating a CPU in software (Stage 3), you hand guest code to the **real
> CPU** using its hardware virtualization extensions (Intel VT-x / AMD-V),
> driven through Linux's `/dev/kvm` API. This is the doorway to contributing
> to QEMU/KVM.

---

## 1. Objective

Write a user-space program that:

1. Opens `/dev/kvm` and creates a **virtual machine**.
2. Allocates host memory and maps it as the VM's **guest physical RAM**.
3. Loads a tiny **16-bit real-mode** x86 program into guest RAM.
4. Creates a **virtual CPU (vCPU)** and points it at the code.
5. Calls `KVM_RUN` so the **hardware** executes the guest natively.
6. Handles **`VM_EXIT`** events — specifically `KVM_EXIT_IO` when the guest
   writes to the serial port, and `KVM_EXIT_HLT` when it halts.

The guest prints `Hello, KVM!` to your terminal — one character per trap out
of the VM. You are writing, in ~150 lines, the same core loop that powers
cloud hypervisors.

---

## 2. Emulation vs. hardware virtualization

Stage 3 and Stage 4 solve the same problem two ways:

| Aspect          | CHIP-8 emulator (Stage 3)     | KVM hypervisor (Stage 4)             |
|-----------------|-------------------------------|--------------------------------------|
| Who executes?   | Your `switch` statement        | The physical CPU, in a guest mode    |
| Speed           | Interpreted, slow              | Near-native                          |
| Instruction set | Made-up (CHIP-8)               | Real x86                             |
| Device access   | Function calls                 | Traps (`VM_EXIT`) to host handlers   |
| Isolation       | None (it's just your process)  | Hardware-enforced (VT-x/AMD-V)       |

KVM is a **thin layer**: it sets up the CPU's virtualization hardware and gets
out of the way. Your program supplies memory and services the exits. That
division of labor — kernel does the CPU plumbing, user space models the
"world" — is exactly QEMU's architecture.

---

## 3. Architecture

```
   user space (this program, "the VMM")          kernel            hardware
 ┌──────────────────────────────────────┐   ┌──────────────┐   ┌────────────┐
 │ open(/dev/kvm)                        │──►│  KVM module  │   │  CPU with  │
 │ KVM_CREATE_VM                         │──►│              │   │  VT-x/AMD-V│
 │ mmap guest RAM + SET_USER_MEMORY_REGION│─►│  builds VMCS │──►│ enters     │
 │ KVM_CREATE_VCPU                       │──►│  / VMCB      │   │ "guest mode"│
 │ SET_SREGS / SET_REGS                  │──►│              │   │ runs guest │
 │ ┌── loop ─────────────────────────┐   │   │              │   │ instrs     │
 │ │ ioctl(KVM_RUN) ────────────────►│───┼──►│  VMLAUNCH    │──►│ ...        │
 │ │                                 │   │   │              │◄──│ VM_EXIT    │
 │ │ read run->exit_reason           │◄──┼───│  decode exit │   │ (IO/HLT)   │
 │ │  KVM_EXIT_IO  -> emulate serial │   │   │              │   └────────────┘
 │ │  KVM_EXIT_HLT -> stop           │   │   └──────────────┘
 │ └─────────────────────────────────┘   │
 └──────────────────────────────────────┘
```

### The `kvm_run` shared structure

`mmap`-ing the vCPU fd gives a `struct kvm_run` shared with the kernel — the
**mailbox** between host and guest. After every `KVM_RUN` you read
`run->exit_reason` to learn *why* the CPU stopped, and for I/O exits the guest's
data sits at `(char*)run + run->io.data_offset`.

### The three ioctl "layers"

- **System ioctls** on the `/dev/kvm` fd: `KVM_GET_API_VERSION`,
  `KVM_CREATE_VM`, `KVM_GET_VCPU_MMAP_SIZE`.
- **VM ioctls** on the VM fd: `KVM_SET_USER_MEMORY_REGION`, `KVM_CREATE_VCPU`.
- **vCPU ioctls** on the vCPU fd: `KVM_GET/SET_SREGS`, `KVM_GET/SET_REGS`,
  `KVM_RUN`.

Keeping these three fds straight is the key mental model.

---

## 4. Important design decisions

1. **Real mode, flat segments.** The simplest way to start a guest is 16-bit
   real mode with every segment base at 0, so a guest offset equals a guest
   physical address. No page tables, no GDT — the least setup that still runs
   real x86. Protected/long mode would require building descriptor tables and
   page tables first.

2. **The serial port as the "hello world" device.** The guest talks to the
   outside world with `out dx, al` to port `0x3f8` (COM1). Each `out` causes a
   `KVM_EXIT_IO`, and the host prints the byte. This is the minimal possible
   emulated device and mirrors how real VMMs implement a UART.

3. **One memory slot for all guest RAM.** A single `mmap`'d region registered
   with `KVM_SET_USER_MEMORY_REGION` at guest physical 0. Real VMMs use several
   slots (RAM, framebuffer, ROM), but one is enough to learn the mechanism.

4. **The VMM only models what the guest touches.** We don't emulate a whole PC.
   We handle exactly two exits (`IO` for the serial port, `HLT` to stop) and
   log anything unexpected. A hypervisor is demand-driven: you implement a
   device only when a guest exit demands it.

5. **Defensive exit handling.** `KVM_EXIT_FAIL_ENTRY`,
   `KVM_EXIT_INTERNAL_ERROR`, and `KVM_EXIT_SHUTDOWN` (triple fault) are all
   handled with diagnostics — these are the exits you hit while debugging bad
   register or memory setup, so surfacing them saves hours.

6. **Guest code is hand-assembled and documented.** The `guest_code[]` bytes
   have inline mnemonics and a matching `guest.asm`, so the "magic numbers" are
   auditable and editable.

---

## 5. End-to-end walkthrough

Running `./tiny_kvm`:

1. **Open + version check** — `open("/dev/kvm")`, confirm `KVM_GET_API_VERSION
   == 12`.
2. **Create VM** — `KVM_CREATE_VM` returns a VM fd.
3. **Guest RAM** — `mmap` 1 MiB, `memcpy` the code to `0x1000` and the string
   `"Hello, KVM!\n"` to `0x8000`, then register the region at guest physical 0.
4. **vCPU** — `KVM_CREATE_VCPU`; `mmap` its `kvm_run` mailbox using
   `KVM_GET_VCPU_MMAP_SIZE`.
5. **Registers** — `GET_SREGS`, flatten all segment bases to 0 (real mode),
   `SET_SREGS`; set `rip = 0x1000`, `rflags = 0x2`, `SET_REGS`.
6. **Run loop** — `KVM_RUN`. The physical CPU enters guest mode and executes:
   `mov dx,0x3f8; mov si,0x8000; loop { al=[si]; if 0 break; out dx,al; si++ }`.
   - Each `out dx, al` → **`VM_EXIT` → `KVM_EXIT_IO`**. Control returns to our
     loop; we read the byte from the `kvm_run` mailbox and `putchar` it.
   - After the string, the guest hits `hlt` → **`KVM_EXIT_HLT`**; we break and
     tear everything down.

You see `Hello, KVM!` assembled one hardware trap at a time — proof the real
CPU ran your guest under hardware isolation.

---

## 6. How the modules interact

```
main()
 ├─ open(/dev/kvm) ─────────────► kvm fd  ── KVM_GET_API_VERSION / MMAP_SIZE
 ├─ ioctl(KVM_CREATE_VM) ───────► vmfd
 │    ├─ mmap(guest RAM) + memcpy(code,string)
 │    └─ ioctl(KVM_SET_USER_MEMORY_REGION)   // guest phys 0 -> host mem
 ├─ ioctl(KVM_CREATE_VCPU) ─────► vcpufd
 │    └─ mmap(vcpufd) ─────────► struct kvm_run  (shared mailbox)
 ├─ KVM_GET_SREGS/SET_SREGS      // real mode, flat segments
 ├─ KVM_SET_REGS                 // rip=0x1000
 └─ loop: KVM_RUN ──► run->exit_reason
              ├─ KVM_EXIT_IO  ─► read run+io.data_offset ─► putchar   (serial)
              └─ KVM_EXIT_HLT ─► teardown (munmap/close)
```

---

## 7. Build & run

> Compiles on any Linux with standard headers. **Running** requires
> `/dev/kvm` (hardware virtualization enabled + `kvm` module loaded).

```bash
cd newbie-ramp-up/stage-4
make                 # produces ./tiny_kvm

# Check KVM is available:
ls -l /dev/kvm       # must exist
# If permission denied: sudo usermod -aG kvm $USER   (re-login), or use sudo

./tiny_kvm
# expected:
#   tiny_kvm: guest output => Hello, KVM!
#   tiny_kvm: guest executed HLT — shutting down VM.
```

**WSL / no `/dev/kvm`?** WSL2 supports nested KVM only with extra
configuration, and a bare kernel may not expose `/dev/kvm` at all. The program
detects this and prints a clear error from `open(/dev/kvm)` — the *code* is
still complete and correct; it just needs a host with virtualization exposed
(a native Linux box, a cloud VM with nested virt, or a properly configured
WSL2 kernel).

Re-assemble the guest (optional, needs `nasm`): `make guest`.

---

## 8. How to build a hypervisor like this from the ground up

**Step 1 — Talk to KVM.** `open("/dev/kvm")` and print
`KVM_GET_API_VERSION`. If this works, virtualization is available to you. This
is the single most important checkpoint — everything else depends on it.

**Step 2 — Create an empty VM.** `KVM_CREATE_VM`. It does nothing yet, but
confirms your process may create VMs.

**Step 3 — Give the guest memory.** `mmap` a region and register it with
`KVM_SET_USER_MEMORY_REGION` at guest physical 0. Decide your memory map now
(where code lives, where data lives).

**Step 4 — The smallest possible guest.** Start with just two bytes: `HLT`
(`0xF4`). Load it at `0x1000`. If your run loop returns `KVM_EXIT_HLT`, your
memory mapping and instruction pointer are correct. Do NOT write a loop yet.

**Step 5 — Create and configure the vCPU.** `KVM_CREATE_VCPU`, `mmap` the
`kvm_run`. `GET_SREGS` → flatten segment bases → `SET_SREGS`. `SET_REGS` with
`rip = 0x1000`, `rflags = 0x2`. Getting `sregs` wrong is the usual cause of
`KVM_EXIT_FAIL_ENTRY`/`SHUTDOWN` — handle those exits explicitly so you can
see them.

**Step 6 — The run loop.** `KVM_RUN` in a loop, `switch (run->exit_reason)`.
Handle `KVM_EXIT_HLT` first (you already trigger it), then add the error exits
for debuggability.

**Step 7 — Add one device: the serial port.** Extend the guest to `out dx, al`
a single character, then handle `KVM_EXIT_IO` (check `direction == OUT` and
`port == 0x3f8`, read from `data_offset`, `putchar`). Seeing one character
print is the real milestone — you have host/guest I/O working.

**Step 8 — Loop the guest.** Only now add the string-printing loop
(`mov si; mov al,[si]; cmp; je; out; inc; jmp`). Multiple `KVM_EXIT_IO`s per
run prove your exit-and-resume cycle is solid.

**Where to go next** (natural extensions, each a mini-project):
- Switch to **protected mode** (build a GDT), then **long mode** (page tables).
- Add `KVM_EXIT_MMIO` handling to emulate a memory-mapped device.
- Inject **interrupts** with `KVM_INTERRUPT` / an in-kernel IRQ chip.
- Load and boot a real **Linux `bzImage`** (the classic
  "kvmtool/`kvm-hello-world`" progression).

**Debugging checklist**
- `KVM_EXIT_FAIL_ENTRY` → bad control/segment registers (revisit `sregs`).
- `KVM_EXIT_SHUTDOWN` → guest triple-faulted (bad code bytes or wrong `rip`).
- Nothing prints → check `io.direction`, `io.port`, and `io.data_offset`.
- `open(/dev/kvm)` EACCES → add user to `kvm` group; ENOENT → no KVM on host.

---

## 9. Files

| File          | Purpose                                                    |
|---------------|------------------------------------------------------------|
| `tiny_kvm.c`  | The whole hypervisor: VM/vCPU setup + the VM_EXIT run loop.|
| `guest.asm`   | Human-readable source for the embedded guest machine code. |
| `Makefile`    | Build rules (`make`, `make debug`, `make guest`, `clean`). |
| `README.md`   | This document.                                             |

---

## 10. Further reading

- Josh Triplett, *Using the KVM API* (LWN.net) — the canonical minimal example
  this project follows.
- `Documentation/virt/kvm/api.rst` in the Linux kernel source (the API bible).
- `dpw/kvm-hello-world` and `kvmtool` — next steps after this program.
- Intel SDM Vol. 3C / AMD APM Vol. 2 — the VT-x / AMD-V architecture behind KVM.
