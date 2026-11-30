#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include "a52.h"
static void need(int ok){if(!ok)exit(2);}
static void decode(const char *path){
 FILE *f=fopen(path,"rb");need(f!=NULL);need(!fseek(f,0,SEEK_END));long n=ftell(f);rewind(f);need(n>0);
 uint8_t *data=calloc((size_t)n+16,1);need(data!=NULL);need(fread(data,1,n,f)==(size_t)n);fclose(f);
 const int layouts[]={A52_3F2R|A52_LFE,A52_MONO,A52_STEREO,A52_DOLBY};
 for(unsigned l=0;l<4;l++){
  a52_state_t *s=a52_init(0);need(s!=NULL);int frames=0,blocks=0;double energy[6]={0};int channels=l==0?6:l==1?1:2;
  for(long pos=0;pos<n;){int sf,sr,br;int size=a52_syncinfo(data+pos,&sf,&sr,&br);need(size>0 && pos+size<=n && sr==48000 && (sf&15)==A52_3F2R);
   int flags=layouts[l];sample_t level=1;need(!a52_frame(s,data+pos,&flags,&level,0));need(flags==layouts[l]);
   for(int b=0;b<6;b++){need(!a52_block(s));sample_t *pcm=a52_samples(s);for(int c=0;c<channels;c++)for(int i=0;i<256;i++){double v=pcm[256*c+i];need(isfinite(v));energy[c]+=v*v;}blocks++;}
   pos+=size;frames++;
  }
  need(frames>=10 && blocks==frames*6);for(int c=0;c<channels;c++)need(energy[c]>0.1);
  printf("BASELINE_DECODE fixture=%s layout=%d frames=%d blocks=%d channels=%d energy0=%.9f\n",path,layouts[l],frames,blocks,channels,energy[0]);a52_free(s);
 }
 free(data);
}
int main(void){decode("fixtures/surround.ac3");decode("fixtures/surround-mixed.ac3");puts("SOURCE_GAP a52_block immediately transforms every parsed block; no future-spectrum staging or gap bridge API");puts("BASELINE_COMPLETE");return 0;
}
