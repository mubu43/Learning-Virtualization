#!/usr/bin/env bash
#
# list-iommu-groups.sh - print every IOMMU group and the PCI devices in it.
#
# The IOMMU group is the granularity of passthrough: you must assign ALL
# devices in a group to the guest (or none). This helper makes group boundaries
# obvious before you pick a device to pass through.
#
# Usage: ./list-iommu-groups.sh
#
set -euo pipefail

shopt -s nullglob
for g in /sys/kernel/iommu_groups/*/devices/*; do
    grp=$(basename "$(dirname "$(dirname "$g")")")
    dev=$(basename "$g")
    # lspci -nns gives "vendor:device" ids + a human label.
    desc=$(lspci -nns "$dev" 2>/dev/null || echo "$dev")
    printf 'IOMMU group %3s  %s\n' "$grp" "$desc"
done | sort -V

echo
echo "Tip: a good passthrough candidate sits in an IOMMU group by itself"
echo "     (or only with its own functions), so the guest gets full isolation."
