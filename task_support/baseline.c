#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "y262api.h"
#define W 64
#define H 64
#define N 12
static FILE *bs,*recon; static int npic,nrecon,errors;
static void error_cb(void *p,int32_t c,int8_t *s) {(void)p;fprintf(stderr,"encoder error %d %s\n",c,s);errors++;}
static void result_cb(void *p,int32_t type,y262_result_t *r) {
    (void)p;
    if(type==Y262_RESULT_BITSTREAM) {
        assert(r->bitstream_unit.i_unit_length>0);
        assert(fwrite(r->bitstream_unit.pui8_unit,1,r->bitstream_unit.i_unit_length,bs)==(size_t)r->bitstream_unit.i_unit_length);
        if(r->bitstream_unit.i_unit_type==0) npic++;
    } else if(type==Y262_RESULT_RECON) {
        assert(r->recon.i_pon==nrecon);
        assert(fwrite(r->recon.pui8_luma,1,W*H,recon)==W*H);
        assert(fwrite(r->recon.pui8_cb,1,W*H/4,recon)==W*H/4);
        assert(fwrite(r->recon.pui8_cr,1,W*H/4,recon)==W*H/4);
        nrecon++;
    }
}
static int compare(const char *other) {
    FILE *a=fopen(".task-build/normal-recon.yuv","rb"),*b=fopen(other,"rb");
    size_t count=0;unsigned maxerr=0;uint64_t sum=0;int x,y;
    assert(a && b);
    while((x=fgetc(a))!=EOF) {y=fgetc(b);assert(y!=EOF);unsigned e=abs(x-y);if(e>maxerr)maxerr=e;sum+=e;count++;}
    assert(fgetc(b)==EOF);assert(count==N*W*H*3/2);assert(maxerr<=3);
    printf("Y262_DECODE_COMPARE frames=%d bytes=%zu max_error=%u abs_sum=%llu\n",N,count,maxerr,(unsigned long long)sum);
    fclose(a);fclose(b);return 0;
}
int main(int argc,char **argv) {
    if(argc==2) return compare(argv[1]);
    y262_configuration_t c; void *enc=y262_create(&c); assert(enc);
    c.i_coded_width=c.i_display_width=W;c.i_coded_height=c.i_display_height=H;
    c.b_interlaced=1;c.i_bframes=0;c.i_lookahead_pictures=10;c.i_keyframe_ref_distance=100;
    c.i_frame_rate_code=3;c.i_rcmode=BITRATE_CONTROL_CQ;c.i_quantizer=3;c.b_variance_aq=0;c.i_quality_for_speed=-100;
    c.pf_error_callback=error_cb;c.pf_result_callback=result_cb;
    assert(y262_initialize(enc,&c)==Y262_INIT_SUCCESS);
    bs=fopen(".task-build/normal.m2v","wb");recon=fopen(".task-build/normal-recon.yuv","wb");assert(bs&&recon);
    uint8_t *mem=y262_alloc(W*H*3/2); assert(mem);
    for(int f=0;f<N;f++) {
        for(int y=0;y<H;y++)for(int x=0;x<W;x++)mem[y*W+x]=(uint8_t)(32+((x+f*3+(y/2)*7)%128)+(y%2)*48);
        for(int y=0;y<H/2;y++)for(int x=0;x<W/2;x++) {
            mem[W*H+y*W/2+x]=(uint8_t)(80+(x+y*3+f*5)%80);
            mem[W*H*5/4+y*W/2+x]=(uint8_t)(96+(x*3+y+f*7)%80);
        }
        y262_input_picture_t p;memset(&p,0,sizeof(p));p.pui8_luma=mem;p.pui8_cb=mem+W*H;p.pui8_cr=mem+W*H*5/4;p.i_frame_structure=Y262_INPUT_PICTURE_FRAME_INTERLACED;
        assert(y262_push_input_picture(enc,&p,f)==Y262_PUSH_INPUT_CONTINUE);
    }
    int rc=0,attempts=0;do{rc=y262_push_input_picture(enc,NULL,N);assert(rc>=0);assert(++attempts<100);}while(rc!=Y262_PUSH_INPUT_FLUSHED);
    assert(!errors&&npic==N&&nrecon==N);y262_deinitialize(enc);y262_dealloc(mem);fclose(bs);fclose(recon);
    bs=fopen(".task-build/normal.m2v","rb");assert(bs);assert(fseek(bs,0,SEEK_END)==0);long sz=ftell(bs);assert(sz>0);rewind(bs);
    uint8_t *buf=malloc((size_t)sz);assert(buf);assert(fread(buf,1,(size_t)sz,bs)==(size_t)sz);int ext=0;
    for(long i=0;i+8<sz;i++)if(buf[i]==0&&buf[i+1]==0&&buf[i+2]==1&&buf[i+3]==0xb5&&(buf[i+4]>>4)==8){assert((buf[i+6]&3)==3);ext++;}
    assert(ext==N);free(buf);fclose(bs);
    printf("Y262_BASELINE input_frames=%d picture_headers=%d frame_extensions=%d bytes=%ld\n",N,npic,ext,sz);return 0;
}
