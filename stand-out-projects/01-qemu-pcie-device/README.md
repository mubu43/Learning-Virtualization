# Project #1 — Custom Emulated PCIe Device for QEMU + a Linux Kernel Driver

> A "stand-out" project. You build **both halves** of a virtual hardware stack:
> a fictional **Crypto Accelerator** PCI device *inside QEMU*, and the *Linux
> kernel driver* that discovers it over the PCIe bus, maps its registers,
> handles its MSI-X interrupts, and exposes it to user space. This is a
> significant enhancement over the Stage 2 char driver: it adds a real device
> model, MMIO BARs, DMA-style data movement, and interrupts.

---

## 1. Objective

Model a PCIe **crypto accelerator** that XOR-encrypts a buffer, and drive it
end to end:

- **QEMU side** (`qemu/crypto_accel.c`): a `PCIDevice` with a config space, a
  MMIO BAR exposing a register file + an SRAM data window, an asynchronous
  "engine" worker thread, and an **MSI-X** interrupt raised on completion.
- **Driver side** (`driver/crypto_accel_drv.c`): a Linux `pci_driver` that
  matches the device, `ioremap`s BAR0, allocates an MSI-X vector, registers an
  ISR, and presents `/dev/crypto_accel` so a program can submit a key + buffer
  and read back the ciphertext.
- **User side** (`driver/ca_test.c`): submits text, prints the transformed
  bytes.

The device/driver contract lives in one shared header,
[`crypto_accel.h`](crypto_accel.h) — both sides include it.

---

## 2. Why this matters for virtualization

This is the closest thing to "contributing to QEMU/KVM" you can do on a laptop.
You touch every layer of the emulated-hardware contract:

| Layer                     | What you implement                              |
|---------------------------|-------------------------------------------------|
| PCI config space          | Vendor/device ID, BAR sizing, MSI-X capability  |
| MMIO register model       | `read`/`write` dispatch on a `MemoryRegionOps`  |
| Device-internal SRAM      | A DMA-like data buffer the guest fills           |
| Asynchronous completion   | A worker thread + interrupt (not synchronous)   |
| Interrupt delivery        | `msix_notify` (device) → threaded ISR (driver)  |
| Guest driver              | probe/remove, `pci_iomap`, `request_irq`         |
| User ABI                  | A char device with a documented wire format      |

Understanding both sides — how the device *raises* an interrupt and how the
driver *services* it — is exactly the "buses/interrupts" and "kernel-mode
debugging" skillset the role wants.

---

## 3. Architecture

```
   guest user space        guest kernel                 QEMU process (host)
 ┌───────────────┐   ┌─────────────────────────┐   ┌───────────────────────────┐
 │ ca_test       │   │ crypto_accel_drv.ko      │   │ crypto_accel.c (device)   │
 │  write(key+   │──►│  write()->crypto_accel_run│  │  MemoryRegionOps          │
 │       buf)    │   │   writeb SRAM (MMIO)  ────┼──►│  crypto_mmio_write        │
 │               │   │   writel KEY/LEN          │   │   -> sram[], key, length  │
 │               │   │   writel CONTROL=START ───┼──►│  start engine thread      │
 │               │   │   wait_for_completion     │   │   (XOR sram with key)     │
 │               │◄──│  ISR: read IRQ_STATUS  ◄──┼───│  msix_notify() on DONE    │
 │  read(buf) ◄──│◄──│   readb SRAM (MMIO)   ◄───┼───│  crypto_mmio_read         │
 └───────────────┘   └─────────────────────────┘   └───────────────────────────┘
```

### MMIO register map (BAR0)

| Offset  | Name         | Acc | Meaning                                    |
|---------|--------------|-----|--------------------------------------------|
| 0x00    | `ID`         | RO  | Magic `0xCA000001` (driver sanity check)   |
| 0x04    | `LIVENESS`   | RW  | Write X, read back `~X` (bus works?)       |
| 0x08    | `STATUS`     | RO  | bit0 BUSY, bit1 DONE                        |
| 0x0C    | `CONTROL`    | WO  | bit0 START, bit1 IRQ_EN, bit2 RESET        |
| 0x10    | `KEY`        | RW  | 8-bit XOR key                              |
| 0x14    | `LENGTH`     | RW  | bytes to process (≤ 4096)                   |
| 0x18    | `IRQ_STATUS` | RO  | pending vector bitmap                       |
| 0x1C    | `IRQ_ACK`    | WO  | write 1 to clear the interrupt              |
| 0x1000+ | `SRAM`       | RW  | 4 KiB device data window                    |

---

## 4. Important design decisions

1. **A shared ABI header is the contract.** [`crypto_accel.h`](crypto_accel.h)
   defines every offset, bit, and ID. Device and driver both include it, so
   they can never drift. This is how real vendor drivers and hardware specs
   stay in sync.

2. **The engine runs on a worker thread, not synchronously.** A real
   accelerator takes time; completing inside the MMIO write would hide the
   whole interrupt path. The device sets `BUSY`, signals a worker thread, and
   only raises the interrupt when the XOR finishes — forcing the driver to use
   a proper sleep/wake completion, exactly like real hardware.

3. **MSI-X, with a legacy INTx fallback.** The device advertises one MSI-X
   vector (`msix_init_exclusive_bar`) and calls `msix_notify`. If the guest
   never enables MSI-X, it falls back to `pci_set_irq` (INTx). The driver
   mirrors this: it tries `PCI_IRQ_MSIX`, then `PCI_IRQ_LEGACY`, and requests a
   **shared** IRQ so the INTx path is correct.

4. **`LIVENESS` register.** A tiny but invaluable debugging affordance: write a
   value, read back its complement. The driver runs this at probe time to prove
   the BAR is mapped and the bus is functioning before trusting anything else.

5. **The ISR is short and acks at the device.** The handler reads
   `IRQ_STATUS`, writes `IRQ_ACK` so the device deasserts, then `complete()`s.
   Returning `IRQ_NONE` when status is 0 makes shared-line handling correct.

6. **Char-device wire format `[key][payload]`.** The simplest ABI that carries
   a key and data in one `write()`. XOR is its own inverse, so a round trip is
   trivially verifiable — great for a first bring-up test.

7. **Full `goto` cleanup ladders on both sides.** Probe unwinds every acquired
   resource in reverse; the device joins its worker thread on exit. Resource
   discipline is non-negotiable in kernel and QEMU code alike.

---

## 5. End-to-end walkthrough

`ca_test "hi" 0x5A`:

1. **User** writes `[0x5A]['h']['i']` to `/dev/crypto_accel`.
2. **Driver `write`** copies it in, calls `crypto_accel_run`:
   - `writeb` each payload byte into the device SRAM window (MMIO).
   - `writel` KEY=0x5A, LENGTH=2.
   - `reinit_completion`, then `writel CONTROL = START|IRQ_EN`.
   - `wait_for_completion_timeout` → the driver thread sleeps.
3. **QEMU device**: the `CONTROL` write sets `BUSY`, flags `work_pending`, and
   wakes the engine thread. The thread XORs `sram[0..1]` with `0x5A`, sets
   `DONE`, clears `BUSY`, and calls `msix_notify` → injects the MSI-X interrupt
   into the guest vCPU.
4. **Driver ISR** fires: reads `IRQ_STATUS`, `writel IRQ_ACK=1`, `complete(&done)`.
5. The sleeping `write` wakes and returns success.
6. **User** `read`s back the SRAM; the driver `readb`s each byte over MMIO.
   The bytes are `'h'^0x5A`, `'i'^0x5A`.

Every arrow that crosses the guest/host boundary is a trap QEMU services — the
same mechanism KVM uses for `VM_EXIT`.

---

## 6. Build & run

> Two build environments: **QEMU** (host) and the **driver** (inside the guest
> VM). Neither builds on a bare-minimum WSL box without the respective
> toolchains/headers — treat as study source unless you set up a QEMU tree and
> a guest kernel.

### A. Build the device into QEMU

```bash
# Copy the model into a QEMU source tree and register it:
cp qemu/crypto_accel.c  <qemu>/hw/misc/
#   then edit hw/misc/meson.build + hw/misc/Kconfig per qemu/meson.build.snippet
cd <qemu> && mkdir -p build && cd build
../configure --target-list=x86_64-softmmu --enable-debug
make -j"$(nproc)"
```

### B. Boot a guest with the device attached

```bash
<qemu>/build/qemu-system-x86_64 \
    -enable-kvm -m 1G \
    -kernel bzImage -append "console=ttyS0" -nographic \
    -drive file=guest.img,if=virtio \
    -device crypto-accel            # <-- our device
```

### C. Build & load the driver inside the guest

```bash
cd driver
make                 # crypto_accel_drv.ko  (needs guest kernel headers)
make user            # ./ca_test
sudo make load
lspci -d 1234:ca01 -v         # see the device + its BAR/MSI-X
dmesg | tail                  # "crypto_accel bound: BAR0=... irq=..."
./ca_test "hello" 0x5A
```

### D. Debug kernel interactions

Start QEMU with `-s -S` (gdb stub, frozen), then in the guest-kernel `vmlinux`:
```bash
gdb vmlinux
(gdb) target remote :1234
(gdb) break crypto_accel_probe
(gdb) break crypto_accel_isr
(gdb) continue
```
Now you can single-step the probe, the MMIO accesses, and the interrupt
handler — the "kgdb / QEMU gdb stub" workflow the project calls for.

---

## 7. How to build a project like this from the ground up

**Phase A — the QEMU device (get it to appear).**
1. Start from `hw/misc/edu.c` as a template. Define your `TypeInfo`,
   `class_init` (vendor/device id), and a `realize` that registers **one MMIO
   BAR** with a `MemoryRegionOps`. Build QEMU, boot any guest, and confirm
   `lspci` shows the device. Nothing else yet.
2. Add an `ID` register returning a magic value, and a `LIVENESS` register
   (write X → read ~X). These two make the device debuggable from the very
   first driver.
3. Add the SRAM window and the KEY/LENGTH/CONTROL/STATUS registers, completing
   the transform **synchronously** first (simplest to verify).
4. Add MSI-X (`msix_init_exclusive_bar`, `msix_vector_use`, `msix_notify`) and
   move the transform onto a worker thread so completion is asynchronous.

**Phase B — the Linux driver (bind and talk).**
5. Write the smallest `pci_driver`: an `id_table` matching your IDs plus empty
   `probe`/`remove`. `insmod` and confirm `probe` runs (`dmesg`).
6. In `probe`: `pci_enable_device`, `pci_set_master`, `pci_request_region`,
   `pci_iomap` BAR0. Read `ID`/`LIVENESS` to prove the mapping works.
7. Add interrupts: `pci_alloc_irq_vectors(PCI_IRQ_MSIX)` + `request_irq`.
   Trigger the device and confirm your ISR fires.
8. Add the char device and the `crypto_accel_run` sequence (fill SRAM →
   program → START → `wait_for_completion` → read back). Wire `read`/`write`.

**Phase C — user space + hardening.**
9. Write `ca_test`; verify a double-encrypt round-trips to the original.
10. Add timeouts, shared-IRQ correctness (`IRQ_NONE`), and full cleanup ladders.
    Debug with the QEMU gdb stub.

**Bring-up checklist**
- `lspci -d 1234:ca01 -vv` shows the BAR and an MSI-X capability.
- Driver `probe` logs a good `ID`/`LIVENESS`.
- Forcing a START raises exactly one interrupt (watch `/proc/interrupts`).
- `ca_test` round-trips correctly for several keys/lengths.

---

## 8. Files

| File                          | Purpose                                            |
|-------------------------------|----------------------------------------------------|
| `crypto_accel.h`              | Shared device/driver ABI (registers, bits, IDs).   |
| `qemu/crypto_accel.c`         | The QEMU PCI device model (MMIO + MSI-X + engine).  |
| `qemu/meson.build.snippet`    | How to compile the device into a QEMU tree.         |
| `driver/crypto_accel_drv.c`   | Linux PCI driver (ioremap, MSI-X ISR, char dev).    |
| `driver/ca_test.c`            | User-space test harness.                            |
| `driver/Makefile`             | Kbuild + user/load/unload targets.                  |
| `README.md`                   | This document.                                      |

---

## 9. Further reading

- QEMU `docs/specs/edu.txt` and `hw/misc/edu.c` — the educational device this
  models.
- *Linux Device Drivers, 3rd ed.* — chapters on PCI and interrupt handling.
- `Documentation/PCI/pci.rst` and `Documentation/PCI/msi-howto.rst` in the
  kernel tree.
