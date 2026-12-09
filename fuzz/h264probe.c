// h264probe: parse an Annex-B file NAL by NAL through read_nal_unit(), one parser instance per file.
// Prints one line per NAL and, at the end, the peak heap held by the parser between NALs.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "h264_stream.h"

#if defined(__APPLE__)
#include <malloc/malloc.h>
static size_t heap_in_use(void) { malloc_statistics_t s; malloc_zone_statistics(NULL, &s); return s.size_in_use; }
#elif defined(__GLIBC__)
#include <malloc.h>
static size_t heap_in_use(void) { struct mallinfo2 m = mallinfo2(); return m.uordblks + m.hblkhd; }
#else
static size_t heap_in_use(void) { return 0; }
#endif

static uint8_t* slurp(const char* path, size_t* n)
{
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t* b = malloc(sz > 0 ? sz : 1);
    if (fread(b, 1, sz, f) != (size_t)sz) { perror("read"); exit(2); }
    fclose(f); *n = (size_t)sz; return b;
}

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s file.264\n", argv[0]); return 2; }
    size_t n; uint8_t* data = slurp(argv[1], &n);
    size_t base = heap_in_use();
    h264_stream_t* h = h264_new();
    size_t peak = heap_in_use() - base;
    size_t i = 0, idx = 0;
    // locate first start code
    while (i + 3 <= n && !(data[i] == 0 && data[i+1] == 0 && data[i+2] == 1)) i++;
    while (i + 3 <= n)
    {
        size_t s = i + 3, e = s;
        while (e + 3 <= n && !(data[e] == 0 && data[e+1] == 0 && (data[e+2] == 1 || data[e+2] == 0))) e++;
        if (e + 3 > n) e = n;
        size_t len = e - s;
        if (len > 0)
        {
            uint8_t* nal = malloc(len);           // exact-size copy so over-reads are visible to ASan
            memcpy(nal, data + s, len);
            int rc = read_nal_unit(h, nal, (int)len);
            free(nal);
            int t = data[s] & 0x1F;
            printf("%zu t=%d %s", idx, t, rc >= 0 ? "ok" : "err");
            if (rc >= 0 && (t == 1 || t == 5))
                printf(" pps=%d fn=%d poc=%d dpoc=%d qpd=%d mb=%d", h->sh->pic_parameter_set_id, h->sh->frame_num,
                       h->sh->pic_order_cnt_lsb, h->sh->delta_pic_order_cnt[0], h->sh->slice_qp_delta, h->sh->first_mb_in_slice);
            else if (rc >= 0 && t == 7)
                printf(" sps=%d", h->sps->seq_parameter_set_id);
            else if (rc >= 0 && t == 8)
                printf(" pps=%d", h->pps->pic_parameter_set_id);
            printf("\n");
            idx++;
            size_t cur = heap_in_use() - base;
            if (cur > peak) peak = cur;
        }
        i = e;
        while (i + 3 <= n && !(data[i] == 0 && data[i+1] == 0 && data[i+2] == 1)) i++;
    }
    h264_free(h);
    free(data);
    fprintf(stderr, "heap_peak_bytes=%zu\n", peak);
    return 0;
}
