#include "h264bsd_decoder.h"
#include "fixture.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int take(storage_t *s,unsigned *count,int mode) {
  u32 id,idr,errors; u8 *p;
  while((p=h264bsdNextOutputPicture(s,&id,&idr,&errors))) {
    if(errors || *count>=2 || h264bsdPicWidth(s)!=1 || h264bsdPicHeight(s)!=1) {
      fprintf(stderr,"picture metadata mismatch count=%u errors=%u\n",*count,errors); return 1;
    }
    for(size_t i=0;i<384;++i) if(p[i]!=starter_sample(i,mode)) {
      fprintf(stderr,"sample mismatch picture=%u offset=%zu got=%u expected=%u\n",*count,i,p[i],starter_sample(i,mode)); return 1;
    }
    ++*count;
  }
  return 0;
}
int main(int argc,char **argv) {
  int observe=argc==2 && !strcmp(argv[1],"observe");
  int mode=observe || (argc==2 && !strcmp(argv[1],"switch"));
  if(argc!=2 || (!mode && strcmp(argv[1],"normal"))) return 2;
  unsigned char data[4096]; size_t len=starter_stream(data,sizeof(data),mode);
  if(mode && !observe) {
    FILE *f=fopen(".task-build/switch.264","wb"); if(!f) return 3;
    if(fwrite(data,1,len,f)!=len) { fclose(f); return 3; } if(fclose(f)) return 3;
  }
  storage_t s; if(h264bsdInit(&s,1)!=0) return 4;
  size_t pos=0; unsigned count=0,steps=0; int rejected=0;
  while(pos<len && ++steps<100) {
    u32 consumed=0,r=h264bsdDecode(&s,data+pos,(u32)(len-pos),steps,&consumed);
    if(consumed>len-pos) return 5;
    pos+=consumed;
    if(r==H264BSD_ERROR || r==H264BSD_PARAM_SET_ERROR || r==H264BSD_MEMALLOC_ERROR) {
      fprintf(stderr,"DECODE_REJECT status=%u consumed=%u offset=%zu\n",r,consumed,pos);
      rejected=1; break;
    }
    if(take(&s,&count,mode)) return 6;
  }
  if(observe) {
    h264bsdShutdown(&s);
    if(!rejected || count!=1) return 7;
    puts("SP_STARTPOINT rejected=1 preceding_idr=1"); return 0;
  }
  h264bsdFlushBuffer(&s);
  if(take(&s,&count,mode)) return 6;
  h264bsdShutdown(&s);
  if(rejected || pos!=len || steps>=100 || count!=2) {
    fprintf(stderr,"incomplete decode count=%u pos=%zu len=%zu\n",count,pos,len); return 8;
  }
  puts(mode?"SP_FIXED_CONSUMER pictures=2 samples=768 errors=0":"IP_BASELINE pictures=2 samples=768 errors=0");
  return 0;
}
