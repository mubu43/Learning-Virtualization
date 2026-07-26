#!/usr/bin/env bash
#
# 03-hugepages.sh - reserve hugepages to back guest RAM (lower TLB pressure).
#
# Backing guest memory with 2 MiB (or 1 GiB) hugepages reduces TLB misses and
# EPT/NPT page-walk overhead — a major win for I/O-heavy passthrough guests.
#
# Usage:
#   ./03-hugepages.sh status
#   sudo ./03-hugepages.sh reserve <count-of-2MiB-pages>   # e.g. 2048 = 4 GiB
#   sudo ./03-hugepages.sh clear
#
set -euo pipefail

HP_SYS=/sys/kernel/mm/hugepages/hugepages-2048kB
NR="$HP_SYS/nr_hugepages"

status() {
    if [[ ! -e "$NR" ]]; then
        echo "2 MiB hugepages not supported on this kernel"; return
    fi
    total=$(cat "$NR")
    free=$(grep HugePages_Free /proc/meminfo | awk '{print $2}')
    size=$(grep Hugepagesize /proc/meminfo | awk '{print $2, $3}')
    echo "Hugepage size : $size"
    echo "Total (2 MiB) : $total pages ($((total * 2)) MiB)"
    echo "Free          : $free pages"
    echo
    echo "Mount for QEMU (once): "
    echo "  sudo mkdir -p /dev/hugepages && sudo mount -t hugetlbfs none /dev/hugepages"
    echo "QEMU arg: -mem-path /dev/hugepages -mem-prealloc"
}

case "${1:-status}" in
  status) status ;;
  reserve)
      [[ $EUID -eq 0 ]] || { echo "run as root" >&2; exit 1; }
      count="${2:?usage: reserve <count>}"
      echo "$count" > "$NR"
      echo "requested $count 2 MiB pages; got $(cat "$NR")"
      status ;;
  clear)
      [[ $EUID -eq 0 ]] || { echo "run as root" >&2; exit 1; }
      echo 0 > "$NR"; echo "cleared hugepage reservation" ;;
  *) echo "usage: $0 {status|reserve <count>|clear}" >&2; exit 2 ;;
esac
