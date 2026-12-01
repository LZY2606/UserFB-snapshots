#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_FLOAT_OUTPUT
#include "minimp3.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
/* Synthetic legal frame builder: zero scalefactors, one positive count1 quadruple.
 * This is a normal production smoke input, not the requested independent oracle. */
static void put(unsigned char *p,int *pos,unsigned v,int n){while(n--){int k=(*pos)++;p[k/8]|=((v>>n)&1)<<(7-k%8);}}
int main(void){
 unsigned char stream[417*4]={0};mp3dec_t d;mp3dec_frame_info_t info;float pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
 int f,g,pos,off=0,n,total=0;double energy=0;
 for(f=0;f<4;f++){
  unsigned char *p=stream+417*f;p[0]=255;p[1]=251;p[2]=144;p[3]=0;pos=32;
  put(p,&pos,0,9);put(p,&pos,0,3);put(p,&pos,0,8);
  for(g=0;g<4;g++){
   put(p,&pos,8,12);put(p,&pos,0,9);put(p,&pos,210,8);put(p,&pos,0,4);
   put(p,&pos,0,1);put(p,&pos,0,15);put(p,&pos,0,4);put(p,&pos,0,3);
   put(p,&pos,0,1);put(p,&pos,0,1);put(p,&pos,1,1);
  }
  if(pos!=288)return 2;
 }
 mp3dec_init(&d);
 for(f=0;f<4;f++){
  n=mp3dec_decode_frame(&d,stream+off,sizeof(stream)-off,pcm,&info);
  if(n!=1152||info.frame_bytes!=417||info.channels!=2||info.hz!=44100)return 3;
  for(g=0;g<n*info.channels;g++){if(!isfinite(pcm[g])){fprintf(stderr,"NONFINITE_PCM frame=%d index=%d\n",f,g);return 4;}energy+=(double)pcm[g]*pcm[g];}
  total+=n;off+=info.frame_bytes;
 }
 if(!(energy>0))return 5;
 printf("MP3_PRODUCTION frames=4 samples=%d bytes=%d finite=1 nonzero=1 reservoir=%d\n",total,off,d.reserv);
 return 0;
}
