#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <common/include/voAAC.h>
#include <common/include/cmnMemory.h>
static unsigned readbits(const unsigned char *p,unsigned *pos,unsigned n){unsigned v=0;while(n--){unsigned k=(*pos)++;v=(v<<1)|((p[k/8]>>(7-k%8))&1);}return v;}
int main(void){
 VO_AUDIO_CODECAPI api;VO_MEM_OPERATOR mem;VO_CODEC_INIT_USERDATA user;VO_HANDLE h=0;
 AACENC_PARAM par;int16_t pcm[2048];unsigned char out[8192];unsigned long hash=2166136261u;
 unsigned f,i,bytes=0,mask=0,pos,seq;VO_U32 rc;
 memset(&api,0,sizeof(api));memset(&mem,0,sizeof(mem));memset(&user,0,sizeof(user));
 voGetAACEncAPI(&api);mem.Alloc=cmnMemAlloc;mem.Copy=cmnMemCopy;mem.Free=cmnMemFree;mem.Set=cmnMemSet;mem.Check=cmnMemCheck;
 user.memflag=VO_IMF_USERMEMOPERATOR;user.memData=&mem;
 if(api.Init(&h,VO_AUDIO_CodingAAC,&user)!=VO_ERR_NONE)return 2;
 par.sampleRate=44100;par.bitRate=64000;par.nChannels=2;par.adtsUsed=1;
 if(api.SetParam(h,VO_PID_AAC_ENCPARAM,&par)!=VO_ERR_NONE)return 3;
 for(f=0;f<12;f++){
  VO_CODECBUFFER input={0},output={0};VO_AUDIO_OUTPUTINFO info={0};
  for(i=0;i<1024;i++){
   int a=(f>=2&&f<=6)?((int)((i*61+f*13)%1024)-512)*8:0;
   pcm[2*i]=(int16_t)a;pcm[2*i+1]=(int16_t)(-a/2);
   if((f==3&&i>=1000)||(f==5&&i<16))pcm[2*i]=(int16_t)((i&1)?24000:-24000);
   if(f==4&&i>=320&&i<352)pcm[2*i+1]=(int16_t)((i&1)?21000:-21000);
  }
  input.Buffer=(VO_PBYTE)pcm;input.Length=sizeof(pcm);
  if(api.SetInputData(h,&input)!=VO_ERR_NONE)return 4;
  output.Buffer=out;output.Length=sizeof(out);rc=api.GetOutputData(h,&output,&info);
  if(rc!=VO_ERR_NONE||output.Length<10||output.Length>sizeof(out))return 5;
  if(info.InputUsed!=sizeof(pcm)||out[0]!=255||(out[1]&0xf6)!=0xf0)return 6;
  if((((out[3]&3u)<<11)|(out[4]<<3)|(out[5]>>5))!=output.Length)return 7;
  pos=56;if(readbits(out,&pos,3)!=1)return 8;readbits(out,&pos,4);if(readbits(out,&pos,1)!=1)return 9;
  readbits(out,&pos,1);seq=readbits(out,&pos,2);mask|=1u<<seq;
  for(i=0;i<output.Length;i++)hash=(hash^out[i])*16777619u;
  bytes+=output.Length;
 }
 if(api.Uninit(h)!=VO_ERR_NONE)return 10;
 if(bytes==0||(mask&4u)==0)return 11;
 printf("AAC_PRODUCTION frames=12 input_frames=12288 adts_lengths=valid short_window=1 bytes=%u window_mask=%u hash=%lu\n",bytes,mask,hash);
 return 0;
}
