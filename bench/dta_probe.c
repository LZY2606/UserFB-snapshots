/* probe <file> <mode>   mode: full|meta|skip|window
 * 通过内存中的 IO 回调读 dta，输出一行 JSON：返回码、回调摘要、解析期间堆峰值、经 IO 回调读取的字节数。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "readstat.h"
#ifdef NO_HQMEM
static size_t hq_mem_cur(void){return 0;} static size_t hq_mem_peak(void){return 0;} static void hq_mem_reset(void){}
#else
size_t hq_mem_cur(void); size_t hq_mem_peak(void); void hq_mem_reset(void);
#endif
typedef struct { unsigned char*buf; size_t len, pos; uint64_t rbytes; } mio;
static int o_open(const char*p,void*c){ ((mio*)c)->pos=0; return 0; }
static int o_close(void*c){ return 0; }
static readstat_off_t o_seek(readstat_off_t off, readstat_io_flags_t wh, void*c){ mio*m=c; int64_t np;
  if(wh==READSTAT_SEEK_SET) np=off; else if(wh==READSTAT_SEEK_CUR) np=(int64_t)m->pos+off; else np=(int64_t)m->len+off;
  if(np<0||np>(int64_t)m->len) return -1; m->pos=(size_t)np; return np; }
static ssize_t o_read(void*b,size_t n,void*c){ mio*m=c; size_t a=m->len-m->pos; if(n<a)a=n; if(a) memcpy(b,m->buf+m->pos,a); m->pos+=a; m->rbytes+=a; return (ssize_t)a; }
static readstat_error_t o_upd(long fl, readstat_progress_handler h, void*u, void*c){ return READSTAT_OK; }
static uint64_t H=0x9E3779B97F4A7C15ULL; static long nvals;
static void mixw(uint64_t w){ H^=w; H*=0xff51afd7ed558ccdULL; H^=H>>29; }
static void mix(const void*p,size_t n){ const unsigned char*q=p; size_t i=0; uint64_t w;
  for(;i+8<=n;i+=8){ memcpy(&w,q+i,8); mixw(w);} w=0; memcpy(&w,q+i,n-i); mixw(w^((uint64_t)n<<56)); }
static int skipmode;
static int on_var(int idx, readstat_variable_t*v, const char*vl, void*ctx){ const char*nm=readstat_variable_get_name(v);
  mixw(idx); if(nm) mix(nm,strlen(nm)); mixw(readstat_variable_get_type(v)); if(vl) mix(vl,strlen(vl));
  if(skipmode && (idx%2==1)) return READSTAT_HANDLER_SKIP_VARIABLE; return READSTAT_HANDLER_OK; }
static int on_val(int obs, readstat_variable_t*v, readstat_value_t val, void*ctx){
  mixw(((uint64_t)obs<<20) ^ (uint64_t)readstat_variable_get_index(v)); int t=readstat_value_type(val);
  mixw(t*4 + readstat_value_is_system_missing(val)*2 + readstat_value_is_tagged_missing(val));
  if(t==READSTAT_TYPE_STRING){ const char*s=readstat_string_value(val); if(s) mix(s,strlen(s)); else mixw(0xdead);} 
  else if(t==READSTAT_TYPE_DOUBLE){ double d=readstat_double_value(val); uint64_t w; memcpy(&w,&d,8); mixw(w);} 
  else if(t==READSTAT_TYPE_FLOAT){ float f=readstat_float_value(val); uint32_t w; memcpy(&w,&f,4); mixw(w);} 
  else mixw((uint64_t)(int64_t)readstat_int32_value(val));
  nvals++; return READSTAT_HANDLER_OK; }
static int on_meta(readstat_metadata_t*m, void*ctx){ mixw((uint64_t)readstat_get_row_count(m)); mixw((uint64_t)readstat_get_var_count(m)); return READSTAT_HANDLER_OK; }
static int on_vl(const char*set, readstat_value_t val, const char*label, void*ctx){ mix(set,strlen(set)); mixw((uint64_t)readstat_int32_value(val)); mix(label,strlen(label)); return READSTAT_HANDLER_OK; }
static int on_note(int i, const char*note, void*ctx){ mixw(i); mix(note,strlen(note)); return READSTAT_HANDLER_OK; }
int main(int argc,char**argv){
  const char*mode=argc>2?argv[2]:"full"; skipmode=!strcmp(mode,"skip");
  FILE*f=fopen(argv[1],"rb"); if(!f) return 2; fseek(f,0,SEEK_END); mio m={0}; m.len=(size_t)ftell(f); rewind(f);
  m.buf=malloc(m.len?m.len:1); if(m.len && fread(m.buf,1,m.len,f)!=m.len) return 2; fclose(f);
  readstat_parser_t*p=readstat_parser_init();
  readstat_set_open_handler(p,o_open); readstat_set_close_handler(p,o_close); readstat_set_seek_handler(p,o_seek);
  readstat_set_read_handler(p,o_read); readstat_set_update_handler(p,o_upd); readstat_set_io_ctx(p,&m);
  readstat_set_metadata_handler(p,on_meta); readstat_set_variable_handler(p,on_var);
  readstat_set_value_label_handler(p,on_vl); readstat_set_note_handler(p,on_note);
  if(strcmp(mode,"meta")) readstat_set_value_handler(p,on_val);
  if(!strcmp(mode,"window")){ readstat_set_row_offset(p,97); readstat_set_row_limit(p,611); }
  hq_mem_reset(); size_t base=hq_mem_cur();
  readstat_error_t e=readstat_parse_dta(p,"upload.dta",NULL);
  size_t pk=hq_mem_peak()-base;
  readstat_parser_free(p);
  printf("{\"rc\":%d,\"nvals\":%ld,\"digest\":\"%016llx\",\"peak_heap\":%zu,\"bytes_read\":%llu,\"file_size\":%zu}\n",
    (int)e,nvals,(unsigned long long)H,pk,(unsigned long long)m.rbytes,m.len);
  return 0;
}
