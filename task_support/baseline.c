#include "kvazaar.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const kvz_api *api;
static void need(int yes,const char *what){if(!yes){fprintf(stderr,"BASELINE_FAIL %s\n",what);exit(3);}}
int main(void){
 api=kvz_api_get(8);need(api!=NULL,"api");
 kvz_config *cfg=api->config_alloc();need(cfg!=NULL,"cfg");need(api->config_init(cfg),"init");
 cfg->width=64;cfg->height=64;
 const char *opts[][2]={{"preset","ultrafast"},{"threads","1"},{"owf","0"},{"wpp","0"},{"gop","0"},{"qp","27"},{"rd","5"},{"rdoq","0"},{"signhide","0"},{"transform-skip","0"},{"intra-chroma-search","1"},{"pu-depth-intra","2-3"},{"pu-depth-inter","2-3"},{"vaq","0"}};
 for(size_t i=0;i<sizeof(opts)/sizeof(opts[0]);++i)need(api->config_parse(cfg,opts[i][0],opts[i][1]),opts[i][0]);
 kvz_encoder *enc=api->encoder_open(cfg);need(enc!=NULL,"open");
 uint64_t hash=1469598103934665603ULL,bytes=0,sse=0;int outputs=0,inter=0;
 for(int n=0;n<5;++n){
  kvz_picture *pic=n<3?api->picture_alloc(64,64):NULL;
  if(n<3){need(pic!=NULL,"picture");pic->pts=n;for(int p=0;p<3;++p){int w=p?32:64;for(int y=0;y<w;++y)for(int x=0;x<w;++x)pic->data[p][y*(pic->stride>>(p?1:0))+x]=(uint8_t)((x*(p+5)+y*(p+9)+((x/5+y/7+n)%3)*71+n*13)&255);}}
  kvz_data_chunk *chunks=NULL;uint32_t len=0;kvz_picture *rec=NULL,*src=NULL;kvz_frame_info info;
  need(api->encoder_encode(enc,pic,&chunks,&len,&rec,&src,&info),"encode");
  if(pic)api->picture_free(pic);
  if(rec){need(src!=NULL,"source");++outputs;if(info.slice_type!=KVZ_SLICE_I)++inter;
   for(int p=0;p<3;++p){int w=p?32:64;for(int y=0;y<w;++y)for(int x=0;x<w;++x){unsigned a=rec->data[p][y*(rec->stride>>(p?1:0))+x],b=src->data[p][y*(src->stride>>(p?1:0))+x];hash=(hash^a)*1099511628211ULL;int d=(int)a-(int)b;sse+=(uint64_t)(d*d);}}
   api->picture_free(rec);api->picture_free(src);
  }
  uint32_t count=0;for(kvz_data_chunk *c=chunks;c;c=c->next){count+=c->len;for(unsigned i=0;i<c->len;++i)hash=(hash^c->data[i])*1099511628211ULL;}need(count==len,"chunks");bytes+=len;if(chunks)api->chunk_free(chunks);
 }
 need(outputs==3&&inter>=1&&bytes>100&&sse>0,"content");
 printf("BASELINE_KVAZAAR frames=%d inter=%d bytes=%"PRIu64" sse=%"PRIu64" hash=%"PRIx64"\n",outputs,inter,bytes,sse,hash);
 api->encoder_close(enc);api->config_destroy(cfg);return 0;
}
