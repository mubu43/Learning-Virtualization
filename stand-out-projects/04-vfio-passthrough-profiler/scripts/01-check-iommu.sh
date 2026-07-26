#!/usr/bin/env bash
#
# 01-check-iommu.sh - verify the host is ready for VFIO PCIe passthrough.
#
# Checks (read-only, safe to run anywhere):
#   - CPU virtualization + IOMMU support
#   - kernel command line has intel_iommu=on / amd_iommu=on + iommu=pt
#   - IOMMU groups are populated (the unit of passthrough isolation)
#   - vfio modules availability
#
# Usage: ./01-check-iommu.sh
#
set -euo pipefail

pass() { printf '  [ OK ] %s\n' "$1"; }
warn() { printf '  [WARN] %s\n' "$1"; }
fail() { printf '  [FAIL] %s\n' "$1"; }

echo "== 1. CPU virtualization support =="
if grep -qE 'vmx|svm' /proc/cpuinfo; then
    pass "VT-x/AMD-V present in /proc/cpuinfo"
else
    fail "No hardware virtualization flags (vmx/svm) — passthrough impossible"
fi

echo "== 2. Kernel command line (IOMMU) =="
cmdline=$(cat /proc/cmdline)
echo "  $cmdline"
if grep -qE 'intel_iommu=on|amd_iommu=on' /proc/cmdline; then
    pass "IOMMU enabled on the kernel command line"
else
    warn "IOMMU not enabled. Add 'intel_iommu=on iommu=pt' (Intel) or"
    warn "'amd_iommu=on iommu=pt' (AMD) to GRUB_CMDLINE_LINUX and update-grub."
fi

echo "== 3. IOMMU groups =="
if [[ -d /sys/kernel/iommu_groups ]] && \
   [[ -n "$(ls -A /sys/kernel/iommu_groups 2>/dev/null)" ]]; then
    ngroups=$(find /sys/kernel/iommu_groups -maxdepth 1 -mindepth 1 -type d | wc -l)
    pass "IOMMU active: $ngroups groups"
    echo "  (run ./list-iommu-groups.sh for the full device-to-group map)"
else
    fail "No IOMMU groups — IOMMU is not active (check BIOS + kernel cmdline)"
fi

echo "== 4. VFIO modules =="
if modinfo vfio-pci >/dev/null 2>&1; then
    pass "vfio-pci module available"
else
    warn "vfio-pci not found (install/enable the module)"
fi

echo
echo "Summary: resolve any [FAIL]/[WARN] above before binding a device."
