#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "nestegg/nestegg.h"

static int64_t fr(void *b, size_t n, void *u){ size_t g=fread(b,1,n,(FILE*)u); return g? (int64_t)g : (feof((FILE*)u)?0:-1); }
static int fs(int64_t o, int w, void *u){ return fseek((FILE*)u,(long)o,w==NESTEGG_SEEK_SET?SEEK_SET:w==NESTEGG_SEEK_CUR?SEEK_CUR:SEEK_END); }
static int64_t ft(void *u){ return ftell((FILE*)u); }

struct rec { unsigned track; uint64_t ts; unsigned chunks; size_t dlen; unsigned char first; int kf; int hasdur; uint64_t dur; };

static int run(const char *path, int chained, struct rec **out, size_t *n) {
  FILE *fp = fopen(path,"rb"); if(!fp){perror("fopen");return 2;}
  nestegg_io io = { fr, fs, ft, fp };
  nestegg *ctx=NULL;
  int rc = chained ? nestegg_init_chained(&ctx, io, NULL, -1)
                   : nestegg_init(&ctx, io, NULL, -1);
  if (rc != 0) { printf("init failed chained=%d\n", chained); fclose(fp); return 1; }
  size_t cap=1024; *out = calloc(cap, sizeof(**out)); *n=0;
  nestegg_packet *p=NULL; int r;
  while ((r=nestegg_read_packet(ctx,&p))==1) {
    if (*n==cap){ cap*=2; *out=realloc(*out,cap*sizeof(**out)); }
    struct rec *e=&(*out)[(*n)++];
    unsigned char *d; size_t l;
    nestegg_packet_track(p,&e->track);
    nestegg_packet_tstamp(p,&e->ts);
    nestegg_packet_count(p,&e->chunks);
    nestegg_packet_data(p,0,&d,&l); e->dlen=l; e->first=l?d[0]:0;
    e->kf = nestegg_packet_has_keyframe(p);
    e->hasdur = nestegg_packet_duration(p,&e->dur)==0;
    nestegg_free_packet(p); p=NULL;
  }
  int err = r<0;
  nestegg_destroy(ctx); fclose(fp);
  return err? 1:0;
}

int main(int argc, char **argv){
  if (argc<2) return 2;
  struct rec *a=NULL,*b=NULL; size_t na=0,nb=0;
  int ra = run(argv[1],0,&a,&na);
  int rb = run(argv[1],1,&b,&nb);
  printf("%s legacy_rc=%d n=%zu  chained_rc=%d n=%zu\n", argv[1], ra, na, rb, nb);
  if (ra||rb) return 1;
  size_t m = na<nb?na:nb;
  for (size_t i=0;i<m;i++){
    if (a[i].track!=b[i].track || a[i].ts!=b[i].ts || a[i].chunks!=b[i].chunks ||
        a[i].dlen!=b[i].dlen || a[i].first!=b[i].first || a[i].kf!=b[i].kf ||
        a[i].hasdur!=b[i].hasdur || (a[i].hasdur && a[i].dur!=b[i].dur)) {
      printf("MISMATCH i=%zu legacy(t=%u ts=%llu ch=%u len=%zu b=%02x kf=%d dur=%llu) chained(t=%u ts=%llu ch=%u len=%zu b=%02x kf=%d dur=%llu)\n",
        i, a[i].track,(unsigned long long)a[i].ts,a[i].chunks,a[i].dlen,a[i].first,a[i].kf,a[i].hasdur?(unsigned long long)a[i].dur:0,
        b[i].track,(unsigned long long)b[i].ts,b[i].chunks,b[i].dlen,b[i].first,b[i].kf,b[i].hasdur?(unsigned long long)b[i].dur:0);
      return 1;
    }
  }
  if (na!=nb){ printf("COUNT DIFF\n"); return 1; }
  printf("IDENTICAL streams: %zu packets\n", na);
  free(a); free(b);
  return 0;
}
