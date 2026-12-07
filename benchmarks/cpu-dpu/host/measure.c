/* Instrumented version of CPU-DPU host/app.c; original source remains intact.
 * Preserves prepare_xfer + synchronous push_xfer in both directions.
 */
#define _POSIX_C_SOURCE 200809L
#include <dpu.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <assert.h>
#include <getopt.h>
#include <unistd.h>
#include <x86intrin.h>
#include "../support/params.h"
#ifndef DPU_BINARY
#define DPU_BINARY "./bin/dpu_code"
#endif
struct sample { uint64_t prepare_ns, push_ns, total_ns; };
static uint64_t now_ns(void) {
    struct timespec t;
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &t)) { perror("clock_gettime"); exit(1); }
    return (uint64_t)t.tv_sec * 1000000000ULL + t.tv_nsec;
}
static void flush_buffer(void *buffer, size_t bytes) {
    for (size_t i = 0; i < bytes; i += 64) _mm_clflush((char *)buffer + i);
    _mm_mfence();
}
int main(int argc, char **argv) {
    struct Params p = input_params(argc, argv);
    if (p.n_reps <= 0 || p.n_warmup < 0 || p.input_size == 0) return 2;
    struct dpu_set_t set, dpu;
    uint32_t count, index;
    DPU_ASSERT(dpu_alloc(NR_DPUS, "backend=hw,nrThreadPerPool=8", &set));
    DPU_ASSERT(dpu_get_nr_dpus(set, &count));
    if (count != 512) { fprintf(stderr, "Expected 512 DPUs, got %u\n", count); return 2; }
    DPU_ASSERT(dpu_load(set, DPU_BINARY, NULL));
    size_t elements = p.exp == 0 ? (size_t)p.input_size * count : p.input_size;
    if (elements % count) return 2;
    size_t bytes = elements * sizeof(uint64_t), per_dpu = bytes / count;
    uint64_t *input = NULL, *output = NULL;
    if (posix_memalign((void **)&input, 64, bytes) || posix_memalign((void **)&output, 64, bytes)) return 2;
    srand(0);
    for (size_t i = 0; i < elements; ++i) input[i] = (uint64_t)rand();
    memset(output, 0, bytes); // Fault in output pages before timing.
    const int iterations = p.n_warmup + p.n_reps;
    struct sample *to = calloc(iterations, sizeof(*to)), *from = calloc(iterations, sizeof(*from));
    if (!to || !from) return 2;
    printf("META,dpus=%u,total_bytes=%zu,bytes_per_dpu=%zu,host_buffer_flush=1,backend=hw,threads_per_pool=8\n",
           count, bytes, per_dpu);
    fflush(stdout);
    for (int rep = 0; rep < iterations; ++rep) {
        // Buffer preparation is outside the timed prepare+push interval.
        flush_buffer(input, bytes);
        uint64_t start = now_ns();
        DPU_FOREACH(set, dpu, index) {
            DPU_ASSERT(dpu_prepare_xfer(dpu, (char *)input + per_dpu * index));
        }
        uint64_t prepared = now_ns();
        DPU_ASSERT(dpu_push_xfer(set, DPU_XFER_TO_DPU, DPU_MRAM_HEAP_POINTER_NAME, 0, per_dpu, DPU_XFER_DEFAULT));
        uint64_t end = now_ns();
        to[rep] = (struct sample){prepared - start, end - prepared, end - start};
        flush_buffer(output, bytes);
        start = now_ns();
        DPU_FOREACH(set, dpu, index) {
            DPU_ASSERT(dpu_prepare_xfer(dpu, (char *)output + per_dpu * index));
        }
        prepared = now_ns();
        DPU_ASSERT(dpu_push_xfer(set, DPU_XFER_FROM_DPU, DPU_MRAM_HEAP_POINTER_NAME, 0, per_dpu, DPU_XFER_DEFAULT));
        end = now_ns();
        from[rep] = (struct sample){prepared - start, end - prepared, end - start};
    }
    const int valid = memcmp(input, output, bytes) == 0;
    for (int rep = 0; rep < iterations; ++rep) {
        const char *phase = rep < p.n_warmup ? "warmup" : "measured";
        const int iter = rep < p.n_warmup ? rep : rep - p.n_warmup;
        printf("SAMPLE,D2P,%s,%d,%lu,%lu,%lu\n", phase, iter, to[rep].prepare_ns, to[rep].push_ns, to[rep].total_ns);
        printf("SAMPLE,P2D,%s,%d,%lu,%lu,%lu\n", phase, iter, from[rep].prepare_ns, from[rep].push_ns, from[rep].total_ns);
    }
    printf("CHECK,%s\n", valid ? "PASS" : "FAIL");
    free(to); free(from); free(input); free(output);
    DPU_ASSERT(dpu_free(set));
    return valid ? 0 : 1;
}
