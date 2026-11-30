#include <stddef.h>
#include <twolame.h>
#include <assert.h>
#include <string.h>
static void setup(twolame_options *o){assert(o);assert(twolame_set_num_channels(o,2)==0);assert(twolame_set_in_samplerate(o,44100)==0);assert(twolame_set_out_samplerate(o,44100)==0);assert(twolame_set_bitrate(o,192)==0);assert(twolame_set_verbosity(o,0)==0);assert(twolame_init_params(o)==0);}
int main(void){
 twolame_options *o=twolame_init(),*reference=twolame_init();
 short pcm[1152*2];unsigned char out[4096]={0},expected[4096]={0};size_t u=99,w=99,tail=99,z=99;int i,r,n,f;
 assert(o&&reference);assert(twolame_set_streaming(o,1)==0);setup(o);setup(reference);
 for(i=0;i<1152*2;i++)pcm[i]=(short)((i*173u)%24001-12000);
 n=twolame_encode_buffer_interleaved(reference,pcm,1152,expected,sizeof expected);assert(n>0);
 f=twolame_encode_flush(reference,expected+n,sizeof expected-n);assert(f>=0);n+=f;
 r=twolame_encode_stream(o,pcm,1152,&u,out,sizeof out,&w,1);assert(r>=0&&r<=2&&u==1152&&w>0&&w<=sizeof out);
 if(r!=2){r=twolame_encode_stream(o,NULL,0,&z,out+w,sizeof out-w,&tail,1);assert(r==2&&z==0&&tail<=sizeof out-w);w+=tail;}
 assert(w==(size_t)n&&!memcmp(out,expected,w));
 twolame_close(&o);twolame_close(&reference);return 0;
}
