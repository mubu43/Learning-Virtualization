#!/usr/bin/env bash
#
# 04-cpu-pinning.sh - pin a running QEMU/VM's vCPU threads to isolated host
# cores to cut scheduling jitter and VM-exit latency.
#
# For best results the target cores should be isolated at boot via the kernel
# cmdline: isolcpus=2,3,4,5 nohz_full=2,3,4,5 rcu_nocbs=2,3,4,5
# This script only pins threads at runtime (reversible, non-destructive).
#
# Usage:
#   ./04-cpu-pinning.sh show <qemu-pid>
#   sudo ./04-cpu-pinning.sh pin <qemu-pid> <core-list e.g. 2,3,4,5>
#
set -euo pipefail

action="${1:-}"; pid="${2:-}"

[[ -n "$action" && -n "$pid" ]] || {
    echo "usage: $0 {show|pin} <qemu-pid> [core-list]" >&2; exit 2; }
[[ -d "/proc/$pid" ]] || { echo "no process $pid" >&2; exit 1; }

# QEMU names each vCPU thread "CPU N/KVM"; collect their TIDs.
mapfile -t vcpu_tids < <(
    for t in /proc/"$pid"/task/*; do
        tid=$(basename "$t")
        name=$(cat "$t/comm" 2>/dev/null || true)
        [[ "$name" == CPU*KVM* ]] && echo "$tid"
    done
)

if [[ "$action" == "show" ]]; then
    echo "vCPU threads of PID $pid:"
    for tid in "${vcpu_tids[@]:-}"; do
        [[ -z "$tid" ]] && continue
        aff=$(taskset -pc "$tid" 2>/dev/null | awk -F: '{print $2}')
        printf "  tid %-7s comm=%-12s affinity=%s\n" \
            "$tid" "$(cat /proc/"$pid"/task/"$tid"/comm)" "$aff"
    done
    exit 0
fi

if [[ "$action" == "pin" ]]; then
    cores="${3:?usage: pin <pid> <core-list>}"
    [[ $EUID -eq 0 ]] || { echo "run as root to change affinity" >&2; exit 1; }
    IFS=',' read -r -a corelist <<< "$cores"
    i=0
    for tid in "${vcpu_tids[@]:-}"; do
        [[ -z "$tid" ]] && continue
        core="${corelist[$(( i % ${#corelist[@]} ))]}"
        taskset -pc "$core" "$tid" >/dev/null
        printf "  pinned vCPU tid %s -> core %s\n" "$tid" "$core"
        i=$((i+1))
    done
    echo "done. Verify with: $0 show $pid"
    exit 0
fi

echo "unknown action '$action'" >&2; exit 2
