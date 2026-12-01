#include <stdio.h>
#include <string.h>
#include "tests/reliability_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{
    (void)expr; (void)file; (void)line;
    return value;
}

int main(void)
{
    size_t spsLen, ppsLen, idrLen;
    unsigned char *sps = rt_sps(2, 2, 2, 2, 10, &spsLen);
    unsigned char *pps = rt_pps(&ppsLen);
    unsigned char *idr;
    rt_bits_t w;
    rt_hdr_t hdr;

    rt_bw_init(&w);
    memset(&hdr, 0, sizeof(hdr));
    hdr.firstMb = 0; hdr.sliceType = 2; hdr.frameNum = 0; hdr.idr = 1;
    hdr.pocType = 2;
    hdr.deblockIdc = 1; hdr.nalRefIdc = 3;
    rt_slice_header(&w, &hdr);
    rt_bw_ue(&w, 0);
    { unsigned blk; for (blk = 0; blk < 16; blk++) rt_bw_put(&w, 1, 1); }
    rt_bw_ue(&w, 0); /* intra chroma pred mode */
    rt_bw_ue(&w, 3); /* Intra4x4 cbp codeNum for cbp=0 */
    { unsigned mb; for (mb = 1; mb < 4; mb++) rt_mb_ipcm(&w, 1, 128); }
    idr = rt_finish_slice(&w, &hdr, &idrLen);
    rt_bw_free(&w);

    printf("sps=%zu pps=%zu idr=%zu\n", spsLen, ppsLen, idrLen);
    {
        storage_t *d = h264bsdAlloc();
        printf("init=%u\n", h264bsdInit(d, 1));
        const unsigned char *nals[3] = {sps, pps, idr};
        size_t lens[3] = {spsLen, ppsLen, idrLen};
        unsigned i;
        for (i = 0; i < 3; i++)
        {
            const u8 *nal = nals[i]; u32 nalLen = (u32)lens[i];
            u32 off = 0, loops = 0;
            for (;;)
            {
                u32 used = 0;
                u32 s = h264bsdDecode(d, (u8 *)(nal + off), nalLen - off, i, &used);
                printf("NAL%u call off=%u len=%u status=%u used=%u loops=%u\n",
                    i, off, nalLen - off, s, used, loops);
                if (s >= H264BSD_ERROR) break;
                u32 id, idr2, err; u8 *pic;
                while ((pic = h264bsdNextOutputPicture(d, &id, &idr2, &err)))
                    printf("  OUTPUT id=%u idr=%u err=%u\n", id, idr2, err);
                if (used == 0) { if (++loops > 32) { printf("STUCK\n"); break; } continue; }
                off += used; loops = 0;
                if (off >= nalLen) break;
            }
        }
        h264bsdFlushBuffer(d);
        { u32 id,idr,err; u8*pic; while((pic=h264bsdNextOutputPicture(d,&id,&idr,&err)))
            printf("FLUSH OUTPUT id=%u idr=%u err=%u\n",id,idr,err); }
        h264bsdShutdown(d); h264bsdFree(d);
    }
    free(sps); free(pps); free(idr);
    return 0;
}
