/*
 * latency_bench.c - a minimal timer-jitter / wakeup-latency benchmark.
 * ---------------------------------------------------------------------------
 * A tiny cyclictest-style probe. It repeatedly sleeps for a fixed interval and
 * measures how late the wakeup actually was (using CLOCK_MONOTONIC). The
 * resulting min/avg/max/p99 latency is a proxy for scheduling jitter — the
 * thing CPU isolation + pinning are meant to reduce for a passthrough guest.
 *
 * Run it on the HOST cores you plan to pin vCPUs to (before and after applying
 * isolcpus/pinning) to quantify the improvement.
 *
 * Build:  cc -std=c11 -O2 -Wall -o latency_bench latency_bench.c
 * Usage:  ./latency_bench [interval_us] [samples]      (defaults: 250 100000)
 *   Pin it to a core to test that core:  taskset -c 3 ./latency_bench
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int cmp_long(const void *a, const void *b)
{
    long x = *(const long *)a, y = *(const long *)b;
    return (x > y) - (x < y);
}

static inline long ns_diff(struct timespec a, struct timespec b)
{
    return (a.tv_sec - b.tv_sec) * 1000000000L + (a.tv_nsec - b.tv_nsec);
}

int main(int argc, char **argv)
{
    long interval_us = (argc > 1) ? atol(argv[1]) : 250;
    long samples     = (argc > 2) ? atol(argv[2]) : 100000;
    if (interval_us <= 0 || samples <= 0) {
        fprintf(stderr, "usage: %s [interval_us] [samples]\n", argv[0]);
        return 2;
    }

    long *lat = malloc(sizeof(long) * samples);
    if (!lat) { perror("malloc"); return 1; }

    struct timespec interval = {
        .tv_sec  = interval_us / 1000000,
        .tv_nsec = (interval_us % 1000000) * 1000,
    };

    long min = 1L << 62, max = 0, sum = 0;

    for (long i = 0; i < samples; i++) {
        struct timespec before, after;
        clock_gettime(CLOCK_MONOTONIC, &before);
        /* Sleep the requested interval; measure the overshoot. */
        nanosleep(&interval, NULL);
        clock_gettime(CLOCK_MONOTONIC, &after);

        long actual  = ns_diff(after, before);
        long jitter  = actual - (interval_us * 1000L);  /* how late we woke */
        if (jitter < 0) jitter = 0;
        lat[i] = jitter;
        if (jitter < min) min = jitter;
        if (jitter > max) max = jitter;
        sum += jitter;
    }

    qsort(lat, samples, sizeof(long), cmp_long);
    long p50 = lat[samples * 50 / 100];
    long p99 = lat[samples * 99 / 100];

    printf("wakeup-latency over %ld samples @ %ld us interval:\n",
           samples, interval_us);
    printf("  min = %6ld ns\n", min);
    printf("  avg = %6ld ns\n", sum / samples);
    printf("  p50 = %6ld ns\n", p50);
    printf("  p99 = %6ld ns\n", p99);
    printf("  max = %6ld ns\n", max);
    printf("(lower and tighter is better; compare before/after CPU isolation)\n");

    free(lat);
    return 0;
}
