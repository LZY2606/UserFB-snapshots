/********************************************************************
 *                                                                  *
 * Strict packet synthesis example.  A truncated packet is rejected  *
 * by vorbis_synthesis_strict() with a diagnostic, while the block   *
 * already synthesized before the failure stays valid and can still  *
 * be handed to vorbis_synthesis_blockin().  The full packet is then *
 * retried successfully.                                             *
 *                                                                  *
 ********************************************************************/

#include <vorbis/codec.h>
#include <vorbis/vorbisenc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *stage_name(vorbis_packet_stage s){
  switch(s){
  case VORBIS_PACKET_STAGE_HEADER:  return "HEADER";
  case VORBIS_PACKET_STAGE_FLOOR:   return "FLOOR";
  case VORBIS_PACKET_STAGE_RESIDUE: return "RESIDUE";
  default:                          return "NONE";
  }
}

int main(void){
  vorbis_info vi;vorbis_comment vc;
  vorbis_dsp_state enc,dec;
  vorbis_block eb,db;
  ogg_packet h[3],op;
  ogg_packet audio[64];
  int na=0,i;
  unsigned char *hcopy[3];

  /* encode a short mono tone with an impulse so blocks are active */
  vorbis_info_init(&vi);
  if(vorbis_encode_init_vbr(&vi,1,8000,.4f)){fprintf(stderr,"enc init\n");return 1;}
  vorbis_comment_init(&vc);
  if(vorbis_analysis_init(&enc,&vi))return 1;
  if(vorbis_block_init(&enc,&eb))return 1;
  if(vorbis_analysis_headerout(&enc,&vc,&h[0],&h[1],&h[2]))return 1;
  /* the encoder reuses header storage once audio is buffered, so keep
     our own copies */
  for(i=0;i<3;i++){
    hcopy[i]=malloc(h[i].bytes);
    if(!hcopy[i])return 1;
    memcpy(hcopy[i],h[i].packet,h[i].bytes);
    h[i].packet=hcopy[i];
  }

  for(i=0;i<2048;i++){
    float **pcm=vorbis_analysis_buffer(&enc,1);
    pcm[0][0]=(float)(0.25*sin(i*.03)+(i%256==0?0.6:0.0));
    vorbis_analysis_wrote(&enc,1);
    while(vorbis_analysis_blockout(&enc,&eb)==1){
      vorbis_analysis(&eb,0);
      vorbis_bitrate_addblock(&eb);
      while(vorbis_bitrate_flushpacket(&enc,&op)){
        if(na>=64){fprintf(stderr,"too many packets\n");return 1;}
        audio[na]=op;
        audio[na].packet=malloc(op.bytes);
        if(!audio[na].packet)return 1;
        memcpy(audio[na].packet,op.packet,op.bytes);
        na++;
      }
    }
  }
  vorbis_analysis_wrote(&enc,0);
  while(vorbis_analysis_blockout(&enc,&eb)==1){
    vorbis_analysis(&eb,0);
    vorbis_bitrate_addblock(&eb);
    while(vorbis_bitrate_flushpacket(&enc,&op)){
      audio[na]=op;
      audio[na].packet=malloc(op.bytes);
      if(!audio[na].packet)return 1;
      memcpy(audio[na].packet,op.packet,op.bytes);
      na++;
    }
  }
  if(na<3){fprintf(stderr,"no audio packets\n");return 1;}

  /* decode side */
  vorbis_info di;vorbis_comment dc;
  vorbis_info_init(&di);vorbis_comment_init(&dc);
  for(i=0;i<3;i++)
    if(vorbis_synthesis_headerin(&di,&dc,h+i)){fprintf(stderr,"bad header\n");return 1;}
  if(vorbis_synthesis_init(&dec,&di))return 1;
  if(vorbis_block_init(&dec,&db))return 1;

  /* 1. synthesize a complete block and leave it pending (not blockin) */
  vorbis_packet_error err;
  if(vorbis_synthesis_strict(&db,audio+0,&err)){
    fprintf(stderr,"first packet unexpectedly failed\n");return 1;
  }
  printf("decoded block 0: window W=%ld pcmend=%d sequence=%lld\n",
         (long)db.W,db.pcmend,(long long)db.sequence);
  float saved_first=db.pcm[0][0];

  /* 2. feed a deliberately truncated copy of the next packet */
  ogg_packet truncated=audio[1];
  truncated.bytes=audio[1].bytes/2;
  int rc=vorbis_synthesis_strict(&db,&truncated,&err);
  printf("truncated packet: rc=%d (expected negative)\n",rc);
  if(rc>=0){fprintf(stderr,"truncation should fail strict decode\n");return 1;}
  printf("  diagnostic stage=%s channel=%d submap=%d bit_offset=%ld\n",
         stage_name(err.stage),err.channel,err.submap,err.bit_offset);

  /* 3. the previously synthesized block survived untouched */
  if(db.sequence!=audio[0].packetno || db.pcm[0][0]!=saved_first){
    fprintf(stderr,"pending block was corrupted by the failure\n");return 1;
  }
  printf("pending block 0 survived: sequence=%lld pcm[0]=%.7g\n",
         (long long)db.sequence,(double)db.pcm[0][0]);

  /* 4. it can still be committed normally, then its PCM drained */
  if(vorbis_synthesis_blockin(&dec,&db)){
    fprintf(stderr,"blockin of preserved block failed\n");return 1;
  }
  long drained=0;float **out;int n;
  while((n=vorbis_synthesis_pcmout(&dec,&out))>0){
    drained+=n;
    if(vorbis_synthesis_read(&dec,n)){fprintf(stderr,"read failed\n");return 1;}
  }
  printf("committed preserved block and drained %ld samples\n",drained);

  /* 5. retry the complete packet; diagnostics must clear on success */
  if(vorbis_synthesis_strict(&db,audio+1,&err)){
    fprintf(stderr,"full packet retry failed\n");return 1;
  }
  if(err.stage!=VORBIS_PACKET_STAGE_NONE || err.channel!=-1 ||
     err.submap!=-1 || err.bit_offset!=-1){
    fprintf(stderr,"diagnostics not cleared on success\n");return 1;
  }
  printf("retried full packet 1: ok, diagnostics cleared (stage=NONE)\n");
  if(vorbis_synthesis_blockin(&dec,&db))return 1;
  while((n=vorbis_synthesis_pcmout(&dec,&out))>0)
    if(vorbis_synthesis_read(&dec,n))return 1;

  /* 6. decode the remainder strictly */
  for(i=2;i<na;i++){
    if(vorbis_synthesis_strict(&db,audio+i,NULL)){
      fprintf(stderr,"packet %d unexpectedly failed\n",i);return 1;
    }
    if(vorbis_synthesis_blockin(&dec,&db))return 1;
    while((n=vorbis_synthesis_pcmout(&dec,&out))>0)
      if(vorbis_synthesis_read(&dec,n))return 1;
  }
  printf("decoded all %d audio packets strictly\n",na);

  for(i=0;i<na;i++)free(audio[i].packet);
  for(i=0;i<3;i++)free(hcopy[i]);
  vorbis_block_clear(&db);vorbis_dsp_clear(&dec);
  vorbis_comment_clear(&dc);vorbis_info_clear(&di);
  vorbis_block_clear(&eb);vorbis_dsp_clear(&enc);
  vorbis_comment_clear(&vc);vorbis_info_clear(&vi);
  puts("STRICT_EXAMPLE_COMPLETE");
  return 0;
}
