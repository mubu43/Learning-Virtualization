#!/usr/bin/env bash
#
# 02-bind-vfio.sh - (un)bind a PCI device to the vfio-pci driver.
#
# Detaches a device from its host driver and attaches it to vfio-pci so it can
# be handed to a guest. This MODIFIES host device binding — it will detach the
# device from its current driver. Do NOT run this on a device the host needs
# (e.g. your only GPU or boot disk controller).
#
# Usage:
#   sudo ./02-bind-vfio.sh   bind   0000:01:00.0
#   sudo ./02-bind-vfio.sh   unbind 0000:01:00.0
#
set -euo pipefail

action="${1:-}"
bdf="${2:-}"

if [[ -z "$action" || -z "$bdf" ]]; then
    echo "usage: $0 {bind|unbind} <PCI-BDF e.g. 0000:01:00.0>" >&2
    exit 2
fi
if [[ $EUID -ne 0 ]]; then
    echo "error: must run as root (sysfs driver binding requires it)" >&2
    exit 1
fi

sysdev="/sys/bus/pci/devices/$bdf"
[[ -d "$sysdev" ]] || { echo "error: no such PCI device $bdf" >&2; exit 1; }

# Read vendor:device so we can register the id with vfio-pci.
vendor=$(cat "$sysdev/vendor"); vendor=${vendor#0x}
device=$(cat "$sysdev/device"); device=${device#0x}

confirm() {
    read -r -p "About to $action $bdf ($vendor:$device). Continue? [y/N] " ans
    [[ "$ans" == "y" || "$ans" == "Y" ]] || { echo "aborted"; exit 0; }
}

if [[ "$action" == "bind" ]]; then
    confirm
    modprobe vfio-pci
    # Detach from the current driver, if any.
    if [[ -e "$sysdev/driver" ]]; then
        echo "$bdf" > "$sysdev/driver/unbind"
        echo "  detached from previous driver"
    fi
    # Tell vfio-pci to claim this vendor:device, then bind.
    echo "$vendor $device" > /sys/bus/pci/drivers/vfio-pci/new_id 2>/dev/null || true
    echo "vfio-pci" > "$sysdev/driver_override"
    echo "$bdf" > /sys/bus/pci/drivers/vfio-pci/bind 2>/dev/null || true
    echo "  bound $bdf to vfio-pci"
    echo "  guest arg: -device vfio-pci,host=$bdf"

elif [[ "$action" == "unbind" ]]; then
    confirm
    echo "$bdf" > "$sysdev/driver/unbind" 2>/dev/null || true
    echo "" > "$sysdev/driver_override"
    # Let the kernel re-probe so the native driver can reclaim it.
    echo "$bdf" > /sys/bus/pci/drivers_probe
    echo "  released $bdf back to host driver probing"
else
    echo "error: unknown action '$action'" >&2
    exit 2
fi
