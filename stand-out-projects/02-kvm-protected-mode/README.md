# Project #2 — A 64-bit KVM Hypervisor with Paging (Long-Mode Enhancement)

> A "stand-out" project, and a deliberate **enhancement** of the Stage 4
> real-mode hypervisor. Stage 4 proved the KVM API by running 16-bit real-mode
> code with no address translation. Here we bring the guest all the way up to
> **64-bit long mode with a real page-table hierarchy** — the "manually
> configure page tables" requirement from Projects.md that Stage 4 omitted.

---

## 1. Objective

Boot a **64-bit** guest under KVM, which forces you to build, by hand, every
piece of machinery a CPU needs to enter long mode:

- A **GDT** with a flat 64-bit code segment (`L=1`), supplied via KVM's segment
  cache.
- A **4-level page-table hierarchy** (`PML4 → PDPT → PD`) identity-mapping the
  first 2 MiB with a single 2 MiB large page.
- The **control-register sequence** that turns paging + long mode on:
  `CR0.PE|PG`, `CR4.PAE`, `EFER.LME|LMA`, and `CR3 = PML4 base`.

The guest then prints a string to the serial port (each `out` is a `VM_EXIT`)
and issues a simple **hypercall** through a dedicated I/O port before halting.

---

## 2. Why long mode is the interesting part

| Capability            | Stage 4 (real mode)      | This project (long mode)          |
|-----------------------|--------------------------|-----------------------------------|
| Address translation   | None (segment×16+offset) | 4-level paging (`CR3`→PML4→…)      |
| Register width        | 16-bit                   | 64-bit (`rax`, `rsi`, …)          |
| Segment setup         | Bases = 0                | GDT with `L=1` 64-bit code segment|
| Control registers     | Defaults                 | `CR0.PG`, `CR4.PAE`, `EFER.LME`   |
| Failure modes         | Rare                     | `FAIL_ENTRY`/`SHUTDOWN` if paging wrong |

Real hypervisors (and OS bootloaders) do exactly this dance to leave real mode
and reach the mode a modern kernel runs in. If you can hand-assemble the page
tables and control registers here, you understand how an OS *boots itself*.

---

## 3. Architecture

```
   host (lm_kvm)                                guest physical memory (2 MiB)
 ┌───────────────────────────┐               ┌──────────────────────────────┐
 │ KVM_CREATE_VM / VCPU      │               │ 0x1000  guest_code (64-bit)   │
 │ mmap guest RAM            │──memcpy──────►│ 0x2000  PML4[0] -> PDPT       │
 │ setup_long_mode():        │               │ 0x3000  PDPT[0] -> PD         │
 │   build PML4/PDPT/PD ─────┼──writes──────►│ 0x4000  PD[0]  -> 2MiB page   │
 │   set CR0/CR4/EFER/CR3    │               │ 0x6000  stack                 │
 │   set 64-bit CS (L=1)     │               │ 0x8000  "Hello ... long mode" │
 │ SET_SREGS / SET_REGS      │               └──────────────────────────────┘
 │ loop: KVM_RUN ────────────┼──► CPU walks page tables, runs 64-bit code
 │   KVM_EXIT_IO 0x3f8  -> putchar (serial)
 │   KVM_EXIT_IO 0x00ff -> hypercall handler
 │   KVM_EXIT_HLT       -> stop
 └───────────────────────────┘
```

### The page-table walk (what the CPU does per memory access)

```
virtual addr ──► CR3 ──► PML4[idx] ──► PDPT[idx] ──► PD[idx] (PS=1) ──► 2 MiB frame
```

Because every table entry maps its slot 0 to the next level and `PD[0]` is a
2 MiB page at physical 0, virtual `0x8000` resolves to physical `0x8000` — an
identity map. That is the simplest mapping that still exercises the full
hardware page walk.

---

## 4. Important design decisions

1. **Identity map with a single 2 MiB large page.** Setting `PTE_PS` at the PD
   level maps 2 MiB with one entry, so we need just three table entries total
   (`PML4[0]`, `PDPT[0]`, `PD[0]`). This is the minimum viable page table — no
   4 KiB PT array required — which keeps the focus on *how* paging is enabled
   rather than on table bookkeeping.

2. **Segments via KVM's cache, not a resident GDT.** KVM lets you populate the
   hidden segment registers directly through `kvm_sregs`. We set `cs.l = 1`
   (64-bit), `cs.db = 0`, `s = 1`, `type = 11`, and flat data segments. This
   avoids hand-building a GDT in guest memory while still being architecturally
   correct — a common simplification in minimal VMMs.

3. **The exact control-register order matters.** Long mode requires
   `CR4.PAE` **and** `EFER.LME` set *before* `CR0.PG`. We set the whole
   `kvm_sregs` in one `KVM_SET_SREGS`, so KVM applies a consistent state; get
   any bit wrong and you get `KVM_EXIT_FAIL_ENTRY` or a triple-fault
   `SHUTDOWN` — which is why those exits are handled with explicit diagnostics.

4. **A hypercall via a reserved I/O port.** Port `0x00FF` is treated as a
   private host/guest channel: the guest `out`s a value and the host prints it.
   This models paravirtual hypercalls (how a guest asks the hypervisor for a
   service) using only the I/O-exit machinery we already have.

5. **2 MiB guest RAM sized to the mapping.** RAM size equals the mapped region,
   so any stray access outside the identity map faults immediately instead of
   silently succeeding — making paging bugs loud.

6. **Guest code is hand-assembled and mirrored in `guest64.asm`.** The bytes
   are auditable, and the `.asm` shows the intent, including the RIP-relative-vs-
   absolute addressing differences that appear in 64-bit mode.

---

## 5. End-to-end walkthrough

`./lm_kvm`:

1. **VM + RAM** — create the VM, `mmap` 2 MiB, copy `guest_code` to `0x1000`
   and the message to `0x8000`, register the region at guest physical 0.
2. **`setup_long_mode`** — write `PML4[0]/PDPT[0]/PD[0]` into guest RAM; set
   `CR3=0x2000`, `CR4.PAE`, `CR0.PE|PG|…`, `EFER.LME|LMA`; load a 64-bit CS and
   flat data segments into `sregs`.
3. **Registers** — `rip = 0x1000`, `rsp = 0x6000`, `rflags = 0x2`.
4. **`KVM_RUN`** — the CPU enables paging, walks `CR3→PML4→PDPT→PD`, and starts
   executing 64-bit instructions at physical `0x1000`.
   - The print loop `out dx, al` → `KVM_EXIT_IO` on port `0x3f8`; host
     `putchar`s each byte. Note the guest read `[rsi]` went through the page
     tables you built.
   - After the string, the guest writes `42` to port `0x00FF` →
     `KVM_EXIT_IO`; host prints `hypercall received, arg=42`.
   - `hlt` → `KVM_EXIT_HLT`; host tears down.

If you see the string and the hypercall line, your GDT, page tables, and
control registers are all correct — a genuinely satisfying milestone.

---

## 6. Build & run

> Compiles anywhere with Linux headers; **running** needs `/dev/kvm`
> (hardware virtualization + `kvm` module). Bare WSL may lack it; the program
> reports that cleanly.

```bash
cd stand-out-projects/02-kvm-protected-mode
make
./lm_kvm
# expected:
#   lm_kvm: booting 64-bit guest...
#   lm_kvm: guest output => Hello from 64-bit long mode!
#   lm_kvm: hypercall received, arg=42
#   lm_kvm: guest HLT — VM stopped.
```

Debug with `make debug && gdb ./lm_kvm`. Re-assemble the guest with
`make guest` (needs `nasm`).

---

## 7. How to build this from the ground up

> Do this **after** Stage 4. Reuse that real-mode VMM as your starting point;
> everything new here is the mode transition.

**Step 1 — Start from a working real-mode VMM (Stage 4).** Confirm it runs and
halts. You will grow it into long mode one register at a time.

**Step 2 — Add the page tables (but stay in real mode).** Write
`PML4/PDPT/PD` into guest memory. They are inert until paging is on, so nothing
changes yet — but you can inspect the bytes and verify your entry math.

**Step 3 — Build the segment descriptors.** Fill `kvm_sregs.cs` as a 64-bit
code segment (`l=1, db=0, s=1, type=11`) and the data segments (`type=3`).
Wrong `l`/`db` here is the classic long-mode bring-up bug.

**Step 4 — Set the control registers in the right order.** `CR4.PAE`,
`EFER.LME|LMA`, `CR3 = PML4`, then `CR0.PE|PG`. Apply with one
`KVM_SET_SREGS`.

**Step 5 — Point RIP at 64-bit code.** Replace the real-mode blob with a tiny
64-bit blob — even just `hlt` (`0xF4`). If `KVM_RUN` returns `KVM_EXIT_HLT`,
you are executing in long mode with paging on. This is the make-or-break
checkpoint.

**Step 6 — Add memory access through paging.** Extend the guest to read a byte
from `0x8000` (`mov al,[rsi]`). If it reads the right value, your page walk is
correct.

**Step 7 — Serial output, then a hypercall.** Add the `out dx,al` print loop,
then a second I/O port for a hypercall. Now you have I/O exits + a paravirtual
channel.

**Debugging map**
- `KVM_EXIT_FAIL_ENTRY` → invalid `sregs` (segment or control-register bits).
- `KVM_EXIT_SHUTDOWN` (triple fault) → bad page tables or wrong `CR3`.
- Runs but reads garbage → page-table entry flags/addresses wrong.
- Nothing prints → check `io.port`/`io.direction`/`data_offset`.

**Where to go next**
- Replace the large page with real 4 KiB pages (add a PT level).
- Map a non-identity region to demonstrate virtual≠physical.
- Set up an IDT + `KVM_INTERRUPT` to take a timer interrupt.
- Progress to loading a Linux `bzImage` (the kvmtool trajectory).

---

## 8. Files

| File           | Purpose                                                     |
|----------------|-------------------------------------------------------------|
| `lm_kvm.c`     | The hypervisor: long-mode setup + page tables + run loop.   |
| `guest64.asm`  | Reference source for the embedded 64-bit guest code.        |
| `Makefile`     | Build rules (`make`, `make debug`, `make guest`, `clean`).  |
| `README.md`    | This document.                                              |

---

## 9. Further reading

- `dpw/kvm-hello-world` (`long_mode` sample) — the direct inspiration.
- Intel SDM Vol. 3A, ch. 4 (Paging) and ch. 9 (mode transitions).
- AMD APM Vol. 2, ch. 5 (Long Mode).
- Josh Triplett, *Using the KVM API* (LWN) for the KVM API foundations.
