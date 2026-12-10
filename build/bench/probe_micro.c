/* Micro-benchmark for measure_write_str_len cost (includes yyjson.c). */
#include "../../src/yyjson.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

static uint64_t ins_now(void) {
#if defined(__APPLE__)
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
        return ri.ri_instructions;
#endif
    return 0;
}

int main(void) {
    size_t N = 64 * 1024 * 1024;
    u8 *buf = (u8 *)malloc(N);
    /* realistic ASCII-heavy stack/base64-ish content with sparse special */
    for (size_t i = 0; i < N; i++) {
        unsigned r = (unsigned)(i * 1103515245u + 12345u);
        buf[i] = (u8)("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 /.:_-+={}()[],\n\t\""[r % 78]);
    }
    /* sprinkle some CJK */
    for (size_t i = 0; i < 20000; i++) { size_t p = (i * 997) % (N - 4); buf[p] = 0xE4; buf[p+1] = 0xB8; buf[p+2] = 0xAD; }

    const char_enc_type *tabs[4] = { enc_table_cpy, enc_table_cpy_slash, enc_table_esc, enc_table_esc_slash };
    bool escs[4] = {0, 0, 1, 1};
    volatile usize sink = 0;
    uint64_t i0 = ins_now();
    for (int rep = 0; rep < 4; rep++) {
        usize tot = 0;
        for (int t = 0; t < 4; t++)
            tot += measure_write_str_len((bool)escs[t], false, buf, N, tabs[t]);
        sink = tot;
    }
    uint64_t i1 = ins_now();
    printf("probe scan: %zu bytes x4 tables x4 reps = %llu MB-scans, ins delta %llu (%.2f ins/byte-scan)\n",
           N, (unsigned long long)(N * 16 / (1024*1024)),
           (unsigned long long)(i1 - i0), (double)(i1 - i0) / (double)(N * 16));
    printf("sink=%zu\n", (size_t)sink);
    free(buf);
    return 0;
}
