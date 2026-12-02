#include <speex/speex.h>
#include <speex/speex_bits.h>
#include <math.h>
#include <stdio.h>
#define REQUIRE(x) do{if(!(x)){fprintf(stderr,"BASELINE_FAIL line=%d\n",__LINE__);return 1;}}while(0)
int main(void){
 for(int mode=1;mode<=2;mode++){
  const SpeexMode *m=speex_lib_get_mode(mode);void *enc=speex_encoder_init(m),*dec=speex_decoder_init(m);REQUIRE(enc&&dec);
  int n=0,lae=0,lad=0,v=5;REQUIRE(speex_encoder_ctl(enc,SPEEX_SET_QUALITY,&v)==0);v=0;REQUIRE(speex_encoder_ctl(enc,SPEEX_SET_VBR,&v)==0);REQUIRE(speex_encoder_ctl(enc,SPEEX_SET_DTX,&v)==0);
  REQUIRE(speex_encoder_ctl(enc,SPEEX_GET_FRAME_SIZE,&n)==0);REQUIRE(n>0&&n<=640);REQUIRE(speex_encoder_ctl(enc,SPEEX_GET_LOOKAHEAD,&lae)==0);REQUIRE(speex_decoder_ctl(dec,SPEEX_GET_LOOKAHEAD,&lad)==0);
  SpeexBits wb,rb;speex_bits_init(&wb);speex_bits_init(&rb);short in[640],out[642];char bytes[1024];double energy=0;int lost_count=0;
  for(int f=0;f<16;f++){
   for(int i=0;i<n;i++)in[i]=(short)(1300*sin((f*n+i)*0.043)+600*cos((f*n+i)*0.079));speex_bits_reset(&wb);REQUIRE(speex_encode_int(enc,in,&wb)>=0);int len=speex_bits_write(&wb,bytes,1024);REQUIRE(len>0&&len<1024);speex_bits_read_from(&rb,bytes,len);
   int lost=f==6||f==10||f==11;lost_count+=lost;out[0]=1729;out[n+1]=1729;REQUIRE(speex_decode_int(dec,lost?NULL:&rb,out+1)==0);REQUIRE(out[0]==1729&&out[n+1]==1729);
   for(int i=0;i<n;i++)energy+=(double)out[i+1]*out[i+1];
  }
  REQUIRE(energy>1);printf("SPEEX_PUBLIC mode=%d frames=16 plc=%d samples=%d encoder_lookahead=%d decoder_lookahead=%d energy=%.0f\n",mode,lost_count,16*n,lae,lad,energy);speex_bits_destroy(&wb);speex_bits_destroy(&rb);speex_encoder_destroy(enc);speex_decoder_destroy(dec);
 }
#ifdef FIXED_POINT
 puts("SPEEX_BASELINE_OK fixed");
#else
 puts("SPEEX_BASELINE_OK float");
#endif
 return 0;
}
