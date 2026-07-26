# Stand-Out Virtualization Projects

Implementations of the advanced "Ways to Stand Out" projects from
[../Projects.md](../Projects.md). These build on the foundational four in
[../newbie-ramp-up/](../newbie-ramp-up/) and target the harder,
resume-differentiating requirements (QEMU device models, paged hypervisors,
SystemC/OOB, and enterprise passthrough tuning).

> None of these were compiled here (bare-minimum WSL). Each folder is complete,
> documented source with a Makefile and a comprehensive README.

| # | Folder | What it is | Relationship to the ramp-up |
|---|--------|-----------|-----------------------------|
| 1 | [01-qemu-pcie-device/](01-qemu-pcie-device/) | A custom emulated **PCIe crypto-accelerator device in QEMU** + a Linux **kernel driver** (MMIO, MSI-X interrupts, char device). | Significant enhancement of Stage 2 (adds a QEMU device model, PCIe bus, and interrupts). |
| 2 | [02-kvm-protected-mode/](02-kvm-protected-mode/) | A **64-bit KVM hypervisor with 4-level page tables** (long mode, GDT, `CR0/CR4/EFER`, a hypercall). | Enhancement of Stage 4 (which was real-mode, no paging). |
| 3 | [03-systemc-bmc-oob/](03-systemc-bmc-oob/) | A **SystemC Out-of-Band management simulator**: a BMC driving sensors/power over an emulated SPI bus, with an IPMI/Redfish command parser. | New domain (SystemC, OOB, SPI/I3C). |
| 4 | [04-vfio-passthrough-profiler/](04-vfio-passthrough-profiler/) | An automated framework to configure **VFIO PCIe passthrough** and profile its latency with `ftrace`/`perf`/**eBPF**. | New domain (systems tuning, tracing). |

Projects.md item #2 ("Minimalist Hypervisor from Scratch") overlapped the
existing Stage 4 project, so instead of duplicating it, project #2 above
implements its distinguishing requirement — **manual page tables / protected
(long) mode** — that Stage 4 did not cover.

Start with each folder's `README.md`; every one includes objective,
architecture, key decisions, an end-to-end walkthrough, module interactions,
build/run steps, and a "build from the ground up" guide.
