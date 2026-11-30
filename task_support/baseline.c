#include "libdcadec/common.h"
#include "libdcadec/exss_parser.h"
#include "libdcadec/xll_decoder.h"
static uint32_t words[256];
static unsigned pos;
static void put(unsigned value,unsigned n){uint8_t *p=(uint8_t*)words;for(unsigned i=n;i--;){assert(pos<sizeof(words)*8);p[pos/8]|=((value>>i)&1)<<(7-pos%8);pos++;}}
static void zero_to(unsigned bit){assert(pos<=bit);while(pos<bit)put(0,1);}
static void crc_at(unsigned first,unsigned last){
    uint8_t *p=(uint8_t*)words;unsigned crc=0xffff;
    for(unsigned i=first;i<last;i++)for(int b=7;b>=0;b--){unsigned top=crc>>15;crc=((crc<<1)&65535)^((((p[i]>>b)&1)^top)?0x1021:0);}
    assert(pos==last*8);put(crc,16);
}
/* A fixed normal mono XLL frame: no adaptive prediction or decorrelation. */
static unsigned normal_frame(void){
    const int samples[8]={-3,5,1,-7,9,0,4,-1};
    memset(words,0,sizeof(words));pos=0;
    put(0x41a29547,32);put(0,4);put(15,8);put(7,5);put(40,8);
    put(0,4);put(0,4);put(3,4);put(7,5);put(0,2);put(0,1);put(1,5);
    zero_to(14*8);crc_at(4,14);
    put(11,10);put(0,4);put(1,1);put(15,5);put(15,5);put(12,4);
    put(0,2);put(0,2);put(0,1);put(0,1);put(0,4);put(0,2);
    zero_to(26*8);crc_at(16,26);
    put(9,8);crc_at(28,29);
    put(1,1);put(0,1);put(0,4);put(7,4);
    for(int i=0;i<8;i++)put(samples[i]<0?(unsigned)(-2*samples[i]-1):(unsigned)(2*samples[i]),8);
    zero_to(41*8);return 41;
}
int main(void){
    unsigned size=normal_frame();struct exss_asset asset={0};
    struct dcadec_context *ctx=dcadec_context_create(DCADEC_FLAG_STRICT);assert(ctx);
    struct xll_decoder *xll=ta_zalloc_size(ctx,sizeof(*xll));assert(xll);
    xll->ctx=ctx;xll->flags=DCADEC_FLAG_STRICT;asset.xll_size=(int)size;
    int ret=xll_parse(xll,(uint8_t*)words,&asset);
    if(ret){fprintf(stderr,"XLL parse=%d\n",ret);return 2;}
    assert(xll->nfailedsegs==0 && xll->nframesamples==8 && xll->nchsets==1);
    assert(xll->chset[0].nchannels==1 && xll->chset[0].freq==48000);
    const int expected[8]={-3,5,1,-7,9,0,4,-1};
    xll_filter_band_data(&xll->chset[0],XLL_BAND_0);
    for(int j=0;j<8;j++)assert(xll->chset[0].out_sample_buffer[0][j]==expected[j]);
    struct xll_decoder d={0};struct xll_chset c={0};int a[8],b[8],lo[8],hi[8];
    d.nframesamples=8;c.decoder=&d;c.nchannels=2;c.nfreqbands=1;
    struct xll_band *band=&c.bands[0];
    for(int j=0;j<8;j++){a[j]=1;b[j]=10;lo[j]=(j+1)%4;hi[j]=j%2;}
    band->msb_sample_buffer[0]=a;band->msb_sample_buffer[1]=b;
    band->fixed_pred_order[0]=1;band->decor_enabled=true;band->decor_coeff[0]=8;
    band->orig_order[0]=1;band->orig_order[1]=0;
    band->nscalablelsbs[0]=2;band->lsb_sample_buffer[0]=lo;
    band->nscalablelsbs[1]=1;band->bit_width_adjust[1]=1;band->lsb_sample_buffer[1]=hi;
    xll_filter_band_data(&c,0);assert(c.out_sample_buffer[0]==b && c.out_sample_buffer[1]==a);
    xll_assemble_msbs_lsbs(&c,0);
    for(int j=0;j<8;j++){assert(b[j]==4*(11+j)+lo[j]);assert(a[j]==2*(j+1)+2*hi[j]);}
    printf("XLL_BASELINE bytes=%u samples=8 rate=48000 pcm=-3,5,1,-7,9,0,4,-1\n",size);
    printf("XLL_ORDER_BASELINE left0=%d right0=%d left7=%d right7=%d\n",b[0],a[0],b[7],a[7]);
    dcadec_context_destroy(ctx);return 0;
}
