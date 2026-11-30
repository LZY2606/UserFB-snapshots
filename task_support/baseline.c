#include <dav1d/dav1d.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(v) do { if (!(v)) { fprintf(stderr,"baseline:%d: %s\n",__LINE__,#v); exit(1); } } while (0)
static unsigned le32(const unsigned char *p) { return p[0]|(unsigned)p[1]<<8|(unsigned)p[2]<<16|(unsigned)p[3]<<24; }
static uint64_t hashes[16];
static int run(const char *path, int threads, int compare) {
    FILE *f=fopen(path,"rb"); NEED(f);
    unsigned char header[32]; NEED(fread(header,1,32,f)==32); NEED(!memcmp(header,"DKIF",4));
    Dav1dSettings s; dav1d_default_settings(&s); s.n_threads=threads; s.max_frame_delay=1; s.apply_grain=0; s.strict_std_compliance=1;
    Dav1dContext *c=NULL; NEED(dav1d_open(&c,&s)==0); int count=0, filters=0;
    for (;;) {
        unsigned char fh[12]; size_t n=fread(fh,1,12,f); if (!n) break; NEED(n==12);
        unsigned len=le32(fh); NEED(len && len<10000000); Dav1dData d={0};
        uint8_t *p=dav1d_data_create(&d,len); NEED(p); NEED(fread(p,1,len,f)==len); d.m.timestamp=count;
        while (d.sz) {
            int ret=dav1d_send_data(c,&d); NEED(ret==0 || ret==DAV1D_ERR(EAGAIN));
            for (;;) {
                Dav1dPicture pic={0}; ret=dav1d_get_picture(c,&pic); if(ret==DAV1D_ERR(EAGAIN)) break; NEED(ret==0);
                NEED(pic.p.w==192 && pic.p.h==258); NEED(pic.p.bpc==8 || pic.p.bpc==10); if(pic.p.bpc==10) NEED(pic.frame_hdr->width[0] < pic.frame_hdr->width[1]); NEED(count<16);
                int sx=pic.p.layout!=DAV1D_PIXEL_LAYOUT_I444, sy=pic.p.layout==DAV1D_PIXEL_LAYOUT_I420;
                uint64_t h=1469598103934665603ULL; unsigned lo=65535,hi=0;
                for(int pl=0;pl<3;pl++) {
                    int w=(pic.p.w+(pl?sx:0))>>(pl?sx:0), ht=(pic.p.h+(pl?sy:0))>>(pl?sy:0);
                    for(int y=0;y<ht;y++) for(int x=0;x<w;x++) {
                        const unsigned char *row=(const unsigned char*)pic.data[pl]+y*pic.stride[!!pl];
                        unsigned v=pic.p.bpc==8?row[x]:((const uint16_t*)row)[x];
                        NEED(v<(1u<<pic.p.bpc)); if(v<lo)lo=v;if(v>hi)hi=v; h=(h^v)*1099511628211ULL;
                    }
                }
                NEED(hi-lo>100); if(compare) NEED(hashes[count]==h); else hashes[count]=h;
                if(pic.frame_hdr->restoration.type[0] || pic.frame_hdr->restoration.type[1] || pic.frame_hdr->restoration.type[2]) filters++;
                printf("FRAME depth=%d threads=%d index=%d hash=%016llx restoration=%d cdef=%d\n",pic.p.bpc,threads,count,(unsigned long long)h,pic.frame_hdr->restoration.type[0],pic.seq_hdr->cdef);
                if(strstr(path,"show-existing") && count==4) NEED(h==hashes[3]);
                count++; dav1d_picture_unref(&pic);
            }
        }
        dav1d_data_unref(&d);
    }
    /* Low-delay fixtures have no hidden pictures or outstanding delayed frames. */
    NEED(count==(int)le32(header+24)); NEED(count==4 || count==5); NEED(filters>0); dav1d_flush(c); dav1d_close(&c); NEED(!c); fclose(f); return count;
}
int main(int argc, char **argv) {
    if (argc==2) { run(argv[1],1,0); return 0; }
    run("fixtures/rows8.ivf",1,0);run("fixtures/rows8.ivf",4,1);
    run("fixtures/rows10.ivf",1,0);run("fixtures/rows10.ivf",4,1);
    run("fixtures/show-existing.ivf",1,0);run("fixtures/show-existing.ivf",4,1);
    puts("BASELINE_AV1_DECODE_OK frames=26 depths=8,10 threaded_match=1 show_existing=1");return 0;
}
