# Project #4 — Linux Boot Optimization & PCIe Passthrough (VFIO) Profiler

> A "stand-out" project aimed at the senior/experience end of the spectrum:
> real-world enterprise virtualization tuning. You build an automated framework
> that prepares a host for **PCIe passthrough (VFIO)**, then **measures** the
> latency/overhead of the virtualized I/O path with `ftrace`, `perf`, and
> **eBPF**, so you can prove which optimizations actually help.

---

## 1. Objective

Create a repeatable toolkit to configure and profile PCIe passthrough:

- **Readiness & setup**: verify IOMMU, inspect IOMMU groups, bind a device to
  `vfio-pci`, reserve hugepages, and pin vCPU threads to isolated cores.
- **Measurement**: quantify wakeup/scheduling jitter (C benchmark), VM-exit
  frequency & latency (eBPF/bpftrace on KVM tracepoints), and host IRQ activity
  (ftrace).
- **Comparison**: a `run-profile.sh` orchestrator that snapshots results into
  timestamped folders so you can diff *baseline* vs *tuned* and build an
  optimization matrix.

---

## 2. Why this matters for virtualization

Passthrough gives a guest near-native access to real hardware, but the last few
microseconds of latency and jitter come from host configuration:
IOMMU/EPT overhead, TLB pressure, IRQ routing, and scheduler noise. Knowing how
to **measure** that overhead — and which knobs move it — is exactly the
"software optimization + real-world enterprise virtualization" skill the role
targets.

| Tuning knob            | What it reduces                                   |
|------------------------|---------------------------------------------------|
| `iommu=pt` + VFIO      | DMA remapping overhead; enables safe passthrough  |
| Hugepages (2M/1G)      | TLB misses, EPT/NPT page-walk cost                 |
| CPU pinning + isolcpus | Scheduler jitter, cross-core migration, VM-exits  |
| `nohz_full`/`rcu_nocbs`| Timer-tick and RCU interruptions on vCPU cores    |
| MSI/MSI-X routing      | Interrupt delivery latency to the guest           |

---

## 3. Architecture

```
   configure (apply yourself)            measure (this framework)
 ┌──────────────────────────┐        ┌────────────────────────────────────┐
 │ 01-check-iommu.sh        │        │ src/latency_bench.c   (jitter)       │
 │ list-iommu-groups.sh     │        │ trace/vmexit_latency.bt (KVM exits)  │
 │ 02-bind-vfio.sh          │        │ trace/irq_latency.sh   (host IRQs)   │
 │ 03-hugepages.sh          │        └────────────────┬───────────────────┘
 │ 04-cpu-pinning.sh        │                         │
 └──────────────────────────┘        ┌────────────────▼───────────────────┐
                                      │ scripts/run-profile.sh              │
                                      │  -> results/<timestamp>-<label>/    │
                                      │     iommu.txt hugepages.txt         │
                                      │     latency.txt vmexit.txt irq.txt  │
                                      └─────────────────────────────────────┘
                                          diff baseline vs tuned = matrix
```

---

## 4. Important design decisions

1. **Separate "configure" from "measure."** The setup scripts change host state
   (binding a device, reserving memory) and are inherently risky; the profiling
   tools are read-only. Keeping them apart means you can profile safely and
   apply tuning deliberately — and `run-profile.sh` only *measures*.

2. **Everything is comparative.** A single latency number is meaningless. The
   orchestrator timestamps and labels each run so you always compare
   *baseline* vs *tuned*. The deliverable is a **matrix**, not one figure.

3. **Guardrails on destructive actions.** `02-bind-vfio.sh` refuses without
   root, validates the BDF, and **prompts for confirmation** before detaching a
   device — because binding your only GPU/boot controller to vfio-pci can make
   the host unusable. This is the operational-safety discipline enterprise work
   demands.

4. **IOMMU groups are surfaced explicitly.** Passthrough isolation is
   per-IOMMU-group, so `list-iommu-groups.sh` makes group boundaries visible
   before you pick a device — the #1 gotcha for first-time passthrough.

5. **Three complementary tracers.** Jitter (userspace `clock_gettime`), VM-exits
   (eBPF on `kvm:kvm_exit`/`kvm_entry`), and host IRQs (ftrace tracepoints) each
   view a different layer of the latency stack. Real bottleneck-hunting needs
   all three angles.

6. **Runtime pinning, boot-time isolation.** `04-cpu-pinning.sh` pins vCPU
   threads live (reversible), while the README documents the `isolcpus`/
   `nohz_full` boot parameters that make pinning actually pay off. Runtime vs
   boot-time separation keeps experiments cheap.

---

## 5. End-to-end workflow

```bash
cd stand-out-projects/04-vfio-passthrough-profiler

# 0. Build the latency probe.
make -C src

# 1. Check the host is passthrough-capable.
./scripts/01-check-iommu.sh
./scripts/list-iommu-groups.sh

# 2. Baseline profile (no tuning yet). Start your guest + a workload first.
sudo ./scripts/run-profile.sh baseline 2,3

# 3. Apply tuning:
sudo ./scripts/03-hugepages.sh reserve 2048          # 4 GiB of 2 MiB pages
sudo ./scripts/02-bind-vfio.sh bind 0000:01:00.0     # hand device to VFIO
#    (launch QEMU: -device vfio-pci,host=0000:01:00.0 -mem-path /dev/hugepages
#                  -mem-prealloc, then pin its vCPUs)
sudo ./scripts/04-cpu-pinning.sh pin <qemu-pid> 2,3

# 4. Tuned profile.
sudo ./scripts/run-profile.sh tuned 2,3

# 5. Compare.
diff -u results/*baseline/latency.txt results/*tuned/latency.txt
```

Each `run-profile.sh` invocation records IOMMU state, hugepage state, wakeup
latency, a 10 s VM-exit histogram (eBPF), and 5 s of host IRQ counts.

---

## 6. Example optimization matrix (fill with YOUR numbers)

The point of the framework is to produce a table like this per host/workload:

| Configuration                      | p99 wakeup jitter | VM-exits/s | Notes                    |
|------------------------------------|-------------------|------------|--------------------------|
| Baseline (no tuning)               | ~e.g. 45 µs       | high       | scheduler noise dominates|
| + hugepages (2 MiB)                | ~lower            | ~same      | fewer EPT walks           |
| + `iommu=pt`                       | ~same             | lower      | skips DMA remapping       |
| + CPU pinning (runtime)            | ~much lower       | lower      | no vCPU migration         |
| + `isolcpus`+`nohz_full`+`rcu_nocbs`| lowest/tightest  | lowest     | dedicated cores           |

> Numbers are placeholders — the deliverable is the *methodology* plus your
> measured matrix on a real machine.

---

## 7. How to build this framework from the ground up

**Step 1 — Readiness first.** Write `01-check-iommu.sh` and
`list-iommu-groups.sh`. You cannot pass through anything until IOMMU is on and
you understand group boundaries. Pure read-only sysfs parsing.

**Step 2 — The safest measurement.** Build `latency_bench.c` — no privileges,
no host changes. Establish a baseline jitter number and learn to pin it with
`taskset`. This becomes your control variable.

**Step 3 — One destructive action, carefully.** Write `02-bind-vfio.sh` with
root checks, BDF validation, and a confirmation prompt. Test on a spare NIC, not
your primary device. Learn the `driver_override` + `new_id` + `bind` dance.

**Step 4 — Memory + CPU tuning.** Add `03-hugepages.sh` (sysfs `nr_hugepages`)
and `04-cpu-pinning.sh` (walk `/proc/<pid>/task`, match `CPU*/KVM` comm, apply
`taskset`). Both should be reversible.

**Step 5 — Deeper tracers.** Add the eBPF VM-exit script (`kvm:kvm_exit`/
`kvm_entry` tracepoints → histogram) and the ftrace IRQ script. These need root
and a running guest to be meaningful.

**Step 6 — Orchestrate + compare.** Write `run-profile.sh` to snapshot all
signals into a timestamped folder. Now every experiment is one command and two
runs `diff` cleanly.

**Step 7 — Boot-time isolation.** Document and apply the `isolcpus`,
`nohz_full`, `rcu_nocbs` kernel parameters; re-run and watch the p99 tighten.
This is where the biggest, most durable wins come from.

**Validation checklist**
- IOMMU group of your target device contains only what you intend to pass.
- `latency_bench` p99 drops after pinning to an isolated core.
- VM-exit count drops under the same guest workload after tuning.
- Guest still boots and the passed device works inside it (`lspci` in guest).

---

## 8. Files

| File                              | Purpose                                            |
|-----------------------------------|----------------------------------------------------|
| `scripts/01-check-iommu.sh`       | Host readiness check (IOMMU, VFIO, cmdline).       |
| `scripts/list-iommu-groups.sh`    | Map PCI devices to IOMMU groups.                   |
| `scripts/02-bind-vfio.sh`         | Bind/unbind a device to `vfio-pci` (guarded).      |
| `scripts/03-hugepages.sh`         | Reserve/inspect/clear 2 MiB hugepages.             |
| `scripts/04-cpu-pinning.sh`       | Pin QEMU vCPU threads to cores.                    |
| `scripts/run-profile.sh`          | Orchestrate a full profiling run into `results/`.  |
| `trace/vmexit_latency.bt`         | eBPF/bpftrace VM-exit count + latency histogram.   |
| `trace/irq_latency.sh`            | ftrace-based host IRQ activity capture.            |
| `src/latency_bench.c`             | Wakeup-jitter benchmark (cyclictest-lite).         |
| `src/Makefile`                    | Build the benchmark.                               |
| `README.md`                       | This document.                                     |

---

## 9. Safety & further reading

- **Danger:** never bind the host's boot storage controller or only GPU to
  vfio-pci; you can lock yourself out. Test on spare devices and keep console
  access.
- Linux docs: `Documentation/driver-api/vfio.rst`, `admin-guide/mm/hugetlbpage.rst`,
  `admin-guide/kernel-parameters.txt` (isolcpus/nohz_full/rcu_nocbs).
- Tools: `bpftrace`/`bcc`, `perf`, `ftrace`, and `rt-tests` (`cyclictest`).
- The Arch Wiki "PCI passthrough via OVMF" is an excellent practical reference.
