#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "tests/reliability_cases.c"

int task_check(int v, const char *e, const char *f, int l) { (void)v;(void)e;(void)f;(void)l; return 0; }

static int feed_one(storage_t *d, const unsigned char *nal, u32 len, u32 tag)
{
    u32 off = 0, loops = 0;
    for (;;)
    {
        u32 used = 0;
        u32 s = h264bsdDecode(d, (u8 *)(nal + off), len - off, tag, &used);
        if (s >= H264BSD_ERROR)
        {
            printf("  NAL tag=%u off=%u status=%u used=%u\n", tag, off, s, used);
            return 1;
        }
        u32 id, idr, err; u8 *pic;
        while ((pic = h264bsdNextOutputPicture(d, &id, &idr, &err)))
            printf("  OUT tag=%u id=%u idr=%u err=%u\n", tag, id, idr, err);
        if (used == 0) { if (++loops > 32) return 2; continue; }
        off += used; loops = 0;
        if (off >= len) break;
    }
    return 0;
}

int main(void)
{
    int iter;
    for (iter = 0; iter < 3; iter++)
    {
        rt_base4_t b = rt_make_base4(0);
        size_t sl;
        unsigned char *skip = rt_build_skip_frame(4, 4, 2, 2, &sl);
        const unsigned char *nals[16]; size_t lens[16];
        unsigned n = rt_base_nals(&b, skip, sl, nals, lens);
        storage_t *d = h264bsdAlloc();
        h264bsdInit(d, 1);
        printf("=== bare iter %d (n=%u) ===\n", iter, n);
        unsigned i; int rc = 0;
        for (i = 0; i < n; i++)
            if ((rc = feed_one(d, nals[i], (u32)lens[i], i)) != 0) break;
        h264bsdFlushBuffer(d);
        { u32 id,idr,err; u8*pic; while((pic=h264bsdNextOutputPicture(d,&id,&idr,&err)))
            printf("  FLUSH OUT id=%u err=%u\n", id, err); }
        h264bsdShutdown(d); h264bsdFree(d);
        free(skip); rt_base4_free(&b);
        if (rc) { printf("BARE FAILED iter %d rc=%d\n", iter, rc); return 1; }
    }
    printf("BARE ALL OK\n");
    return 0;
}
