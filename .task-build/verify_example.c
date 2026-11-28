#include "lame.h"
#include <stdio.h>
#include <stdlib.h>
static const int br[16]={0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
static const int srt[4]={44100,48000,32000,0};
int main(int argc,char**argv){
 FILE*f=fopen(argv[1],"rb"); fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,0);
 unsigned char*d=malloc(n); fread(d,1,n,f); fclose(f);
 int p=0,frames=0,rates[16]={0},info=0;
 if(d[0]=='I'&&d[1]=='D'&&d[2]=='3') p=10+(((d[6]&0x7f)<<21)|((d[7]&0x7f)<<14)|((d[8]&0x7f)<<7)|d[9]);
 int start=p;
 while(p<n){
   if(n-p<4||d[p]!=0xff||(d[p+1]&0xe0)!=0xe0){printf("bad sync %d\n",p);return 1;}
   int ix=d[p+2]>>4,six=(d[p+2]>>2)&3,pad=(d[p+2]>>1)&1;
   int fl=144000*br[ix]/srt[six]+pad;
   for(int i=p+4;i<p+40&&i<p+fl-3;i++) if(d[i]=='X'&&d[i+1]=='i'&&d[i+2]=='n'&&d[i+3]=='g'){info=1;break;}
   rates[ix]++; frames++; p+=fl;
 }
 int distinct=0;for(int i=1;i<15;i++) if(rates[i]) distinct++;
 printf("parsed frames=%d distinct=%d xing=%d\n",frames,distinct,info);
 hip_t h=hip_decode_init(); short l[1152],r[1152]; int samples=0,nonzero=0,errs=0;
 for(int q=0;q<n;q+=137){int len=n-q>137?137:n-q; int g=hip_decode1(h,d+q,len,l,r); if(g<0)errs++; else{samples+=g;for(int k=0;k<g;k++)nonzero|=(l[k]||r[k]);}}
 for(int k=0;k<500;k++){int g=hip_decode1(h,0,0,l,r);if(g<0)break;if(!g)break;samples+=g;for(int z=0;z<g;z++)nonzero|=(l[z]||r[z]);}
 hip_decode_exit(h);
 printf("decoded samples=%d nonzero=%d errors=%d\n",samples,nonzero,errs);
 if(info!=1||distinct<2||errs||samples<700*1152||!nonzero) return 2;
 puts("EXAMPLE_MP3_OK");
 return 0;
}
