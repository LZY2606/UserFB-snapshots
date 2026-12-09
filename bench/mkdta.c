/* mkdta <out> <version> <rows> <hotK> <hotSize> <uniqMin> <uniqMax> <seed> [labels]  用 ReadStat writer 生成带 strL 的 dta */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "readstat.h"
static uint64_t s;
static uint64_t rnd(void){ s^=s<<13; s^=s>>7; s^=s<<17; return s; }
static ssize_t wr(const void*b,size_t n,void*ctx){ return fwrite(b,1,n,(FILE*)ctx)==n? (ssize_t)n : -1; }
static char* mkstr(size_t n){ char*p=malloc(n+1); for(size_t i=0;i<n;i++){ uint64_t r=rnd()%64; p[i]= r<26?'a'+r: r<52?'A'+r-26: r<62?'0'+r-52: r==62?' ':'.'; } p[n]=0; return p; }
int main(int argc,char**argv){
  if(argc<9) return 2;
  const char*out=argv[1]; int ver=atoi(argv[2]); long rows=atol(argv[3]); int K=atoi(argv[4]); size_t hs=strtoul(argv[5],0,10);
  size_t umin=strtoul(argv[6],0,10), umax=strtoul(argv[7],0,10); s=strtoull(argv[8],0,10)*2654435761u|1; int labels=argc>9;
  FILE*f=fopen(out,"wb"); if(!f) return 2;
  readstat_writer_t*w=readstat_writer_init(); readstat_set_data_writer(w,wr); readstat_writer_set_file_format_version(w,ver);
  readstat_label_set_t*ls=NULL;
  if(labels){ ls=readstat_add_label_set(w,READSTAT_TYPE_INT32,"grp"); for(int i=0;i<12;i++){ char b[40]; snprintf(b,sizeof b,"group %d label",i); readstat_label_int32_value(ls,i,b);} }
  readstat_variable_t*vid=readstat_add_variable(w,"id",READSTAT_TYPE_INT32,0);
  readstat_variable_t*vnote=readstat_add_variable(w,"note",READSTAT_TYPE_STRING_REF,0);
  readstat_variable_t*vcode=readstat_add_variable(w,"code",READSTAT_TYPE_STRING,12);
  readstat_variable_t*vhot=readstat_add_variable(w,"boiler",READSTAT_TYPE_STRING_REF,0);
  readstat_variable_t*vx=readstat_add_variable(w,"x",READSTAT_TYPE_DOUBLE,0);
  readstat_variable_t*vg=readstat_add_variable(w,"grp",READSTAT_TYPE_INT32,0);
  if(ls) readstat_variable_set_label_set(vg,ls);
  readstat_string_ref_t**u=malloc(sizeof(void*)*(rows?rows:1)); readstat_string_ref_t**h=malloc(sizeof(void*)*(K?K:1));
  for(int k=0;k<K;k++){ char*t=mkstr(hs + k*977); h[k]=readstat_add_string_ref(w,t); free(t);}
  for(long r=0;r<rows;r++){ u[r]=NULL; if(r%11==5) continue; size_t n=umin+rnd()%(umax-umin+1); char*t=mkstr(n); u[r]=readstat_add_string_ref(w,t); free(t);}
  if(readstat_begin_writing_dta(w,f,rows)) return 3;
  for(long r=0;r<rows;r++){
    readstat_begin_row(w);
    readstat_insert_int32_value(w,vid,(int32_t)r);
    if(u[r]) readstat_insert_string_ref(w,vnote,u[r]); else readstat_insert_missing_value(w,vnote);
    char code[13]; snprintf(code,sizeof code,"C%07ld",r*7919%10000000); readstat_insert_string_value(w,vcode,code);
    if(K && r%13) readstat_insert_string_ref(w,vhot,h[(r*5+r/K)%K]); else readstat_insert_missing_value(w,vhot);
    readstat_insert_double_value(w,vx,(double)r*0.25);
    readstat_insert_int32_value(w,vg,(int32_t)(r%14));
    readstat_end_row(w);
  }
  readstat_error_t e=readstat_end_writing(w); readstat_writer_free(w); fclose(f);
  if(e){ fprintf(stderr,"write err %s\n",readstat_error_message(e)); return 1;} return 0;
}
