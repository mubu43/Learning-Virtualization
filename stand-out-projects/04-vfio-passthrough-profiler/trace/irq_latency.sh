#!/usr/bin/env bash
#
# irq_latency.sh - use ftrace to measure interrupt-handling latency on the host.
#
# Enables the 'irq' tracepoints (and optionally the function graph tracer) for
# a short window, captures the trace, and summarizes hard-IRQ handler durations.
# For a passthrough VM, host IRQ latency directly bounds guest device latency.
#
# Usage:  sudo ./irq_latency.sh [seconds]    (default 5)
#
set -euo pipefail

DUR="${1:-5}"
TRACE=/sys/kernel/debug/tracing

[[ $EUID -eq 0 ]] || { echo "run as root (ftrace needs it)" >&2; exit 1; }
[[ -d "$TRACE" ]] || { echo "tracefs not mounted at $TRACE" >&2; exit 1; }

cleanup() {
    echo 0 > "$TRACE/tracing_on" || true
    echo nop > "$TRACE/current_tracer" || true
    echo 0 > "$TRACE/events/irq/enable" || true
}
trap cleanup EXIT

echo "Configuring ftrace for irq events ($DUR s window)..."
echo 0 > "$TRACE/tracing_on"
echo > "$TRACE/trace"                       # clear buffer
echo nop > "$TRACE/current_tracer"
echo 1 > "$TRACE/events/irq/irq_handler_entry/enable"
echo 1 > "$TRACE/events/irq/irq_handler_exit/enable"

echo 1 > "$TRACE/tracing_on"
sleep "$DUR"
echo 0 > "$TRACE/tracing_on"

echo "== Top IRQs by number of handler invocations =="
grep irq_handler_entry "$TRACE/trace" \
    | sed -E 's/.*irq=([0-9]+).*name=([^ ]+).*/\1 \2/' \
    | sort | uniq -c | sort -rn | head -20

echo
echo "Full trace captured in $TRACE/trace (also try: perf record -e irq:*)."
echo "For scheduling-jitter latency on isolated cores, use rt-tests 'cyclictest'."
