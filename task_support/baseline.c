#include <twolame.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define N (1152*9+137)
static short pcm[2*N],l[N],r[N];
static unsigned char a[32768],b[32768];
static twolame_options *setup(int vbr){
 twolame_options *o=twolame_init(); assert(o);
 assert(twolame_set_num_channels(o,2)==0);
 assert(twolame_set_in_samplerate(o,44100)==0);
 assert(twolame_set_out_samplerate(o,44100)==0);
 assert(twolame_set_mode(o,TWOLAME_STEREO)==0);
 assert(twolame_set_bitrate(o,192)==0);
 assert(twolame_set_psymodel(o,3)==0);
 assert(twolame_set_error_protection(o,1)==0);
 assert(twolame_set_padding(o,vbr?TWOLAME_PAD_NO:TWOLAME_PAD_ALL)==0);
 assert(twolame_set_verbosity(o,0)==0);
 assert(twolame_set_VBR(o,vbr)==0);
 assert(twolame_init_params(o)==0); return o;
}
static int frames(const unsigned char *p,int n,int *pads){
 const int br[16]={0,32,48,56,64,80,96,112,128,160,192,224,256,320,384,0};
 int at=0,k=0;*pads=0;
 while(at<n){unsigned h;int len,pad,rate;
  assert(n-at>=6);h=(unsigned)p[at]<<24|(unsigned)p[at+1]<<16|(unsigned)p[at+2]<<8|p[at+3];
  assert((h&0xffe00000u)==0xffe00000u);assert(((h>>19)&3)==3);assert(((h>>17)&3)==2);assert(((h>>16)&1)==0);
  rate=(h>>12)&15;assert(br[rate]);pad=(h>>9)&1;*pads+=pad;len=144000*br[rate]/44100+pad;assert(len>=6&&at+len<=n);at+=len;k++;
 }assert(at==n);return k;
}
int main(void){
 unsigned x=17;int i,v;
 for(i=0;i<N;i++){x=x*1664525u+1013904223u;l[i]=(short)((x>>17)-16000);r[i]=(short)(((x>>8)&32767)-16000);pcm[2*i]=l[i];pcm[2*i+1]=r[i];}
 for(v=0;v<2;v++){
  twolame_options *o=setup(v),*q=setup(v);int na,nb=0,p=0,k=0,f,pad;
  memset(a,0,sizeof a);memset(b,0,sizeof b);
  na=twolame_encode_buffer_interleaved(o,pcm,N,a,sizeof a);assert(na>0);
  f=twolame_encode_flush(o,a+na,sizeof a-na);assert(f>0);na+=f;
  while(p<N){int n=(k++%3==0?1:k%3==1?37:2049);if(n>N-p)n=N-p;
   f=twolame_encode_buffer(q,l+p,r+p,n,b+nb,sizeof b-nb);assert(f>=0);nb+=f;p+=n;}
  f=twolame_encode_flush(q,b+nb,sizeof b-nb);assert(f>0);nb+=f;
  assert(na==nb&&!memcmp(a,b,na));assert(frames(a,na,&pad)==10);if(!v)assert(pad>0&&pad<10);
  printf("MP2_BASELINE vbr=%d frames=10 bytes=%d padded=%d chunk_equal=1\n",v,na,pad);
  twolame_close(&o);twolame_close(&q);
 }
 puts("MP2_BASELINE_OK");return 0;
}
