/* Compare probe implementations' instruction cost per scanned byte. */
#include "../../src/yyjson.c"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#endif

static uint64_t ins_now(void) {
    struct rusage_info_v4 ri;
    if (proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&ri) == 0)
        return ri.ri_instructions;
    return 0;
}

/* Implementation A: table-based lean probe (current src). */
__attribute__((noinline)) usize probeA(bool esc, bool inv, const u8 *s, usize n,
                                       const char_enc_type *t) {
    return measure_write_str_len(esc, inv, s, n, t);
}

/* Implementation B: range-check fast scan. */
__attribute__((noinline)) usize probeB(bool esc, bool slash, const u8 *s, usize n) {
    const u8 *p = s, *e = s + n;
    usize out = 2;
    while (p < e) {
        unsigned b = *p;
        if (b < 0x20) { out += 6; p++; }
        else if (b == 0x22 || b == 0x5C) { out += 2; p++; }
        else if (b == 0x2F) { out += slash ? 2 : 1; p++; }
        else if (b < 0x80) { out += 1; p++; }
        else {
            unsigned ns;
            if ((b & 0xE0) == 0xC0) ns = 2;
            else if ((b & 0xF0) == 0xE0) ns = 3;
            else if ((b & 0xF8) == 0xF0) ns = 4;
            else { out += esc ? 6 : 1; p++; continue; }
            usize g = (usize)(e - p);
            if (g > ns) g = ns;
            out += !esc ? g : (ns == 4 ? 12 : 6);
            p += g;
        }
    }
    return out;
}

/* Implementation C: like B but controls counted exactly-ish via table-free
   special list and hot plain path with explicit pointer end. */
__attribute__((noinline)) usize probeC(bool esc, bool slash, const u8 *s, usize n) {
    const u8 *p = s, *e = s + n;
    usize out = 2;
    while (p < e) {
        u8 b = *p;
        if (b >= 0x20 && b < 0x7F && b != 0x22 && b != 0x5C &&
            !(slash && b == 0x2F)) { out += 1; p++; }
        else if (b < 0x20) {
            /* named short escapes: 08,09,0A,0C,0D -> 2; others -> 6 */
            out += (b == 0x08 || b == 0x09 || b == 0x0A || b == 0x0C || b == 0x0D) ? 2 : 6;
            p++;
        } else if (b == 0x22 || b == 0x5C || (slash && b == 0x2F)) {
            out += 2; p++;
        } else if (b < 0x80) {
            out += 1; p++; /* '/' when !slash */
        } else {
            unsigned ns = ((b & 0xE0) == 0xC0) ? 2 : ((b & 0xF0) == 0xE0) ? 3
                        : ((b & 0xF8) == 0xF0) ? 4 : 0;
            if (!ns) { out += esc ? 6 : 1; p++; }
            else {
                usize g = (usize)(e - p); if (g > ns) g = ns;
                out += !esc ? g : (ns == 4 ? 12 : 6);
                p += g;
            }
        }
    }
    return out;
}

int main(void) {
    size_t N = 64 * 1024 * 1024;
    u8 *buf = (u8 *)malloc(N);
    const char alpha[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 /.:_-+={}()[],\n\t\"\\";
    size_t al = strlen(alpha);
    for (size_t i = 0; i < N; i++) buf[i] = (u8)alpha[i % al];
    for (size_t i = 0; i < 20000; i++) { size_t p = (i * 997) % (N - 4); buf[p] = 0xE4; buf[p+1] = 0xB8; buf[p+2] = 0xAD; }

    volatile usize sink = 0;
    uint64_t i0, i1;
    int reps = 8; /* each impl scans N*? : call 4 flag combos per rep */
    i0 = ins_now();
    for (int r = 0; r < reps; r++) {
        sink = probeA(0,0,buf,N,enc_table_cpy) + probeA(0,1,buf,N,enc_table_cpy_slash)
             + probeA(1,0,buf,N,enc_table_esc) + probeA(1,1,buf,N,enc_table_esc_slash);
    }
    i1 = ins_now();
    printf("A table: %.2f ins/byte-scan\n", (double)(i1-i0)/(double)(N*4*reps));

    i0 = ins_now();
    for (int r = 0; r < reps; r++) {
        sink = probeB(0,0,buf,N) + probeB(0,1,buf,N) + probeB(1,0,buf,N) + probeB(1,1,buf,N);
    }
    i1 = ins_now();
    printf("B range: %.2f ins/byte-scan\n", (double)(i1-i0)/(double)(N*4*reps));

    i0 = ins_now();
    for (int r = 0; r < reps; r++) {
        sink = probeC(0,0,buf,N) + probeC(0,1,buf,N) + probeC(1,0,buf,N) + probeC(1,1,buf,N);
    }
    i1 = ins_now();
    printf("C range2: %.2f ins/byte-scan\n", (double)(i1-i0)/(double)(N*4*reps));
    printf("sink=%zu\n", (size_t)sink);
    free(buf);
    return 0;
}
