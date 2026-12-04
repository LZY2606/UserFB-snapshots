#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdarg.h>
#include "nestegg/nestegg.h"

static int64_t fr(void *b, size_t n, void *u){ size_t g=fread(b,1,n,(FILE*)u); return g? (int64_t)g : (feof((FILE*)u)?0:-1); }
static int fs(int64_t o, int w, void *u){ return fseek((FILE*)u,(long)o,w==NESTEGG_SEEK_SET?SEEK_SET:w==NESTEGG_SEEK_CUR?SEEK_CUR:SEEK_END); }
static int64_t ft(void *u){ return ftell((FILE*)u); }

static void logger(nestegg *ctx, unsigned sev, char const *fmt, ...){
  (void)ctx; va_list ap; va_start(ap,fmt);
  fprintf(stderr, "[log sev=%u] ", sev); vfprintf(stderr, fmt, ap); fputc('\n', stderr);
  va_end(ap);
}

int main(int argc, char **argv){
  if (argc<2) return 2;
  FILE *fp=fopen(argv[1],"rb"); if(!fp){perror("fopen");return 2;}
  nestegg_io io={fr,fs,ft,fp};
  nestegg *ctx=NULL;
  int rc = nestegg_init_chained(&ctx, io, logger, -1);
  if (rc!=0){ printf("INIT FAILED\n"); fclose(fp); return 1; }
  unsigned tracks=0; nestegg_track_count(ctx,&tracks);
  uint64_t scale=0; nestegg_tstamp_scale(ctx,&scale);
  printf("init ok tracks=%u scale=%llu\n", tracks, (unsigned long long)scale);
  nestegg_packet *p=NULL; int r; unsigned n=0;
  uint64_t lastts=0; unsigned lasttr=999;
  while ((r=nestegg_read_packet(ctx,&p))==1){
    unsigned tr=0; uint64_t ts=0;
    nestegg_packet_track(p,&tr); nestegg_packet_tstamp(p,&ts);
    lastts=ts; lasttr=tr; ++n;
    if (n<=3 || n>265) printf("pkt %u track=%u ts=%llu\n", n, tr, (unsigned long long)ts);
    nestegg_free_packet(p); p=NULL;
  }
  printf("stop r=%d packets=%u last track=%u last ts=%llu\n", r, n, lasttr, (unsigned long long)lastts);
  nestegg_destroy(ctx); fclose(fp);
  return r<0?1:0;
}
