#!/usr/bin/env bash
#
# run-profile.sh - orchestrate a before/after PCIe-passthrough profiling run.
#
# This ties the pieces together into a repeatable experiment:
#   1. snapshot host readiness (IOMMU, hugepages)
#   2. run the wakeup-latency benchmark on the target cores
#   3. capture VM-exit stats via eBPF while a workload runs in the guest
#   4. capture host IRQ activity via ftrace
#   5. drop results into ./results/<timestamp>/ for comparison
#
# It is intentionally non-destructive: it measures, it does not reconfigure the
# host. Apply the tuning (bind-vfio, hugepages, pinning) yourself, then re-run
# to compare against the baseline.
#
# Usage:
#   sudo ./run-profile.sh <label> [cores]     e.g. sudo ./run-profile.sh baseline 2,3
#
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
label="${1:-run}"
cores="${2:-0}"
stamp="$(date +%Y%m%d-%H%M%S)"
outdir="$here/../results/${stamp}-${label}"
mkdir -p "$outdir"

echo "== Profiling run '$label' -> $outdir =="

echo "-- host readiness --"
"$here/01-check-iommu.sh"          | tee "$outdir/iommu.txt"       || true
"$here/03-hugepages.sh" status     | tee "$outdir/hugepages.txt"   || true

echo "-- wakeup latency on cores [$cores] --"
bench="$here/../src/latency_bench"
if [[ -x "$bench" ]]; then
    taskset -c "${cores%%,*}" "$bench" 250 50000 | tee "$outdir/latency.txt"
else
    echo "  (build src/latency_bench first: make -C ../src)" | tee "$outdir/latency.txt"
fi

echo "-- VM-exit profile (10 s of eBPF; needs a guest running a workload) --"
if command -v bpftrace >/dev/null 2>&1; then
    timeout 10 bpftrace "$here/../trace/vmexit_latency.bt" \
        > "$outdir/vmexit.txt" 2>&1 || true
    echo "  saved $outdir/vmexit.txt"
else
    echo "  bpftrace not installed; skipping VM-exit profile" \
        | tee "$outdir/vmexit.txt"
fi

echo "-- host IRQ activity (5 s ftrace) --"
"$here/../trace/irq_latency.sh" 5 > "$outdir/irq.txt" 2>&1 || true
echo "  saved $outdir/irq.txt"

echo
echo "Done. Compare two runs with:  diff -u results/<baseline>/latency.txt results/<tuned>/latency.txt"
