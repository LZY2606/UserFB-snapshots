#include "opusenc.h"
#include "ogg_check.h"
#include <math.h>
int main(int argc,char **argv) {
  struct capture c={0}; int err,i; opus_int16 pcm[8820];
  OpusEncCallbacks cb={capture_write,capture_close};
  OggOpusComments *comments=ope_comments_create();
  OggOpusEnc *enc=ope_encoder_create_callbacks(&cb,&c,comments,44100,2,0,&err);
  if(!enc || err) return 2;
  for(i=0;i<4410;i++) {pcm[2*i]=(opus_int16)(6000*sin(i*.071));pcm[2*i+1]=(opus_int16)(4000*cos(i*.019));}
  if(ope_encoder_ctl(enc,OPE_SET_SERIALNO(23002)) || ope_encoder_write(enc,pcm,4410) || ope_encoder_drain(enc)) return 3;
  ope_encoder_destroy(enc); ope_comments_destroy(comments);
  if(c.closes!=1 || inspect_ogg(c.data,c.size,4800)) return 4;
  if(argc==2) {FILE *f=fopen(argv[1],"wb"); if(!f) return 5; if(fwrite(c.data,1,c.size,f)!=c.size || fclose(f)) return 6;}
  printf("BASELINE_REAL_ENCODE input=4410 rate=44100 bytes=%zu close=%d\n",c.size,c.closes); free(c.data); return 0;
}
