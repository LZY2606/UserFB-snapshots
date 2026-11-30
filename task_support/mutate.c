#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int c,char **v){
 const char *old,*replacement;FILE *f;long n;char *s,*at,*next;int mode;
 if(c!=4)return 2;mode=atoi(v[1]);
 if(mode==1){old="(double)(bits + filler_bits) / h->sps->vui.hrd.i_bit_rate_unscaled";replacement="(double)bits / h->sps->vui.hrd.i_bit_rate_unscaled";}
 else if(mode==2){old="buffer_diff = (uint64_t)bitrate * h->sps->vui.i_num_units_in_tick * h->fenc->i_cpb_duration;";replacement="buffer_diff = (uint64_t)bitrate * h->sps->vui.i_num_units_in_tick * h->fenc->i_cpb_duration * 2;";}
 else if(mode==3){old="pic_out->hrd_timing = h->fenc->hrd_timing;";replacement="{ x264_hrd_t current = h->fenc->hrd_timing; pic_out->hrd_timing = previous_hrd; previous_hrd = current; }";}
 else return 2;
 f=fopen(v[2],"rb");if(!f)return 3;if(fseek(f,0,SEEK_END)|| (n=ftell(f))<0 || fseek(f,0,SEEK_SET))return 4;
 s=calloc((size_t)n+1,1);if(!s||fread(s,1,n,f)!=(size_t)n||fclose(f))return 5;
 at=strstr(s,old);if(!at||strstr(at+strlen(old),old))return 6;
 /* Single-thread-only diagnostic-retention mutant: thread-local between calls, never changes normal source. */
 if(mode==3){const char *anchor="static int encoder_frame_end( x264_t *h, x264_t *thread_current,";
  char *def=strstr(s,anchor);if(!def)return 7;next=strstr(def+strlen(anchor),anchor);if(next)def=next;
  def=strchr(def,'{');if(!def||def>at)return 8;
  f=fopen(v[3],"wb");if(!f)return 9;
  fwrite(s,1,(size_t)(def-s+1),f);fputs("\n    static _Thread_local x264_hrd_t previous_hrd;\n",f);
  fwrite(def+1,1,(size_t)(at-def-1),f);
 }else {f=fopen(v[3],"wb");if(!f)return 9;fwrite(s,1,(size_t)(at-s),f);}
 fputs(replacement,f);fputs(at+strlen(old),f);free(s);return fclose(f)?10:0;
}
