#include "opusenc.h"
#include "ogg_check.h"
typedef char require_would_block_value[(OPE_WOULD_BLOCK==1)?1:-1];
int main(void) {
  struct capture c={0}; OpusEncCallbacks cb={capture_write,capture_close}; int err,used=0,r;
  opus_int16 pcm[226]={0}; float f[2]={0};
  OggOpusComments *co=ope_comments_create();
  OggOpusEnc *en=ope_encoder_create_callbacks(&cb,&c,co,44100,2,0,&err);
  if(!en || err || ope_encoder_enable_nonblocking(en)) return 20;
  /* A successful call may accept a proper prefix, including no input
     while advancing already owned state. Never resend accepted frames. */
  int accepted=0, calls=0;
  while(accepted<113 && calls++<4096) {
    used=-1;
    r=ope_encoder_write_some(en,pcm+2*accepted,113-accepted,&used);
    if((r!=0 && r!=OPE_WOULD_BLOCK) || used<0 || used>113-accepted) return 21;
    accepted+=used;
  }
  if(accepted!=113) return 21;
  used=-1; r=ope_encoder_write_float_some(en,f,0,&used);
  if(r!=0 || used!=0 || ope_encoder_resume(en)) return 22;
  if(ope_encoder_drain_nonblocking(en) || c.closes!=1) return 23;
  if(ope_encoder_resume(en) || ope_encoder_drain_nonblocking(en)) return 24;
  ope_encoder_destroy(en); ope_comments_destroy(co);
  if(c.closes!=1 || inspect_ogg(c.data,c.size,123)) return 25;
  free(c.data); puts("API_PROBE_COMPLETE"); return 0;
}
