#include "linne_encoder.h"
#include "linne_decoder.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
int main(void) {
    enum { N=2048, CAP=65536 };
    int32_t left[N],right[N],a[N],b[N];
    const int32_t *input[2]={left,right}; int32_t *output[2]={a,b};
    uint8_t packed[CAP]; uint32_t bytes=0; struct LINNEHeader h;
    struct LINNEEncoderConfig ec={2,1024,3,128};
    struct LINNEDecoderConfig dc={2,3,128,1};
    struct LINNEEncodeParameter p={2,16,48000,1024,0,LINNE_CH_PROCESS_METHOD_MS,0,0};
    struct LINNEEncoder *e=LINNEEncoder_Create(&ec,0,0);
    struct LINNEDecoder *d=LINNEDecoder_Create(&dc,0,0);
    assert(e && d);
    for(int i=0;i<N;i++){left[i]=(i%101-50)*37;right[i]=left[i]+(i%3-1);}
    assert(LINNEEncoder_SetEncodeParameter(e,&p)==LINNE_APIRESULT_OK);
    assert(LINNEEncoder_EncodeWhole(e,input,N,packed,CAP,&bytes)==LINNE_APIRESULT_OK);
    assert(bytes>30 && bytes<2*N*2+64);
    assert(LINNEDecoder_DecodeHeader(packed,bytes,&h)==LINNE_APIRESULT_OK);
    assert(h.codec_version==2 && h.bits_per_sample==16 && h.num_samples==N);
    assert(LINNEDecoder_DecodeWhole(d,packed,bytes,output,2,N)==LINNE_APIRESULT_OK);
    assert(!memcmp(left,a,sizeof left) && !memcmp(right,b,sizeof right));
    uint8_t expected[CAP]; FILE *gold=fopen("task_support/fixtures/legacy16.linne","rb"); assert(gold); size_t goldsize=fread(expected,1,CAP,gold); fclose(gold); assert(goldsize==bytes && !memcmp(expected,packed,bytes));
    FILE *f=fopen(".task-build/legacy.linne","wb");assert(f);assert(fwrite(packed,1,bytes,f)==bytes);fclose(f);
    printf("LINNE_BASELINE codec=%u frames=%u channels=%u bytes=%u PCM_EXACT\n",h.codec_version,h.num_samples,h.num_channels,bytes);
    LINNEEncoder_Destroy(e);LINNEDecoder_Destroy(d);return 0;
}
