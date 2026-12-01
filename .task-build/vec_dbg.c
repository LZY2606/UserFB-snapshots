#include <stdio.h>
#include <string.h>
#include "tests/reliability_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{ (void)expr; (void)file; (void)line; return value; }

int main(void)
{
    rt_base4_t b = rt_make_base4(0);
    size_t vLen;
    unsigned char *vf = rt_build_vector_frame(0, 0, &vLen);
    const unsigned char *nals[16]; size_t lens[16];
    unsigned n = rt_base_nals(&b, vf, vLen, nals, lens);
    storage_t *d = h264bsdAlloc();
    h264bsdInit(d, 1);
    h264bsdEnableReliability(d, 1);
    unsigned i;
    for (i = 0; i < n; i++)
    {
        const u8 *nal = nals[i]; u32 nalLen = (u32)lens[i];
        u32 off = 0, loops = 0;
        for (;;)
        {
            u32 used = 0;
            u32 s = h264bsdDecode(d, (u8 *)(nal + off), nalLen - off, i, &used);
            printf("NAL%u off=%u len=%u status=%u used=%u loops=%u\n",
                i, off, nalLen - off, s, used, loops);
            if (s >= H264BSD_ERROR) break;
            u32 id, idr, err; u8 *pic;
            while ((pic = h264bsdNextOutputPicture(d, &id, &idr, &err)))
                printf("  OUT id=%u idr=%u err=%u\n", id, idr, err);
            if (used == 0) { if (++loops > 32) { printf("STUCK\n"); break; } continue; }
            off += used; loops = 0;
            if (off >= nalLen) break;
        }
    }
    h264bsdShutdown(d); h264bsdFree(d);
    free(vf); rt_base4_free(&b);
    return 0;
}
