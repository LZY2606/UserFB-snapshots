#include "codec2.h"
#include "codec2_internal.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
int main(void){
 struct CODEC2 *e=codec2_create(CODEC2_MODE_1300),*a=codec2_create(CODEC2_MODE_1300),*b=codec2_create(CODEC2_MODE_1300);
 short in[320],oa[320],ob[320]; unsigned char bits[7];float weak[52],strong[52];long long energy=0;int f,i;
 assert(e&&a&&b);assert(codec2_samples_per_frame(a)==320&&codec2_bits_per_frame(a)==52);
 for(f=0;f<8;f++){
  for(i=0;i<320;i++)in[i]=(short)(6000*sin(2*3.141592653589793*147*(f*320+i)/8000)+2000*sin(2*3.141592653589793*294*(f*320+i)/8000));
  memset(bits,0,sizeof(bits));codec2_encode(e,bits,in);
  for(i=0;i<52;i++){int one=(bits[i/8]>>(7-i%8))&1;weak[i]=one?-0.01f:0.01f;strong[i]=one?-30.0f:30.0f;}
  codec2_set_softdec(a,weak);codec2_set_softdec(b,strong);codec2_decode(a,oa,bits);codec2_decode(b,ob,bits);
  for(i=0;i<10;i++){assert(isfinite(a->prev_lsps_dec[i]));assert(a->prev_lsps_dec[i]==b->prev_lsps_dec[i]);}
  for(i=0;i<320;i++)energy+=(long long)oa[i]*oa[i];
 }
 assert(energy>1000000);printf("CODEC2_BASELINE frames=8 samples=2560 lsp_endpoint_same=1 energy=%lld\n",energy);
 codec2_destroy(e);codec2_destroy(a);codec2_destroy(b);return 0;
}
