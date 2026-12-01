/* Fixed caller only: the requested production algorithm is absent from this seed. */
#include "kvazaar.h"
#include "joint_intra.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static void require(int v){if(!v){fputs("JOINT_CONSUMER_FAIL\n",stderr);exit(7);}}
int main(void){
 const kvz_api *a=kvz_api_get(8);require(a!=NULL);kvz_config *c=a->config_alloc();require(c!=NULL);require(a->config_init(c));c->width=32;c->height=32;
 const char *o[][2]={{"preset","ultrafast"},{"threads","1"},{"owf","0"},{"wpp","0"},{"gop","0"},{"qp","27"},{"rd","5"},{"rdoq","0"},{"signhide","0"},{"transform-skip","0"},{"intra-chroma-search","1"},{"pu-depth-intra","2-3"},{"vaq","0"},{"joint-intra","1"}};
 for(unsigned i=0;i<sizeof(o)/sizeof(o[0]);++i)require(a->config_parse(c,o[i][0],o[i][1]));
 kvz_encoder *e=a->encoder_open(c);require(e!=NULL);kvz_joint_intra_stats_t st={0};require(kvz_joint_intra_get_stats(e,&st)==1);require(st.decisions==0&&st.trials==0&&st.sse==0);require(kvz_joint_intra_get_stats(NULL,&st)==0);require(kvz_joint_intra_get_stats(e,NULL)==0);
 int frames=0;unsigned bytes=0;
 for(int n=0;n<3;++n){kvz_picture *p=n==0?a->picture_alloc(32,32):NULL;if(p){for(int k=0;k<3;++k){int w=k?16:32;for(int y=0;y<w;++y)for(int x=0;x<w;++x)p->data[k][y*(p->stride>>(k?1:0))+x]=(uint8_t)((x*19+y*7+k*41)&255);}}
 kvz_data_chunk *b=NULL;uint32_t len=0;kvz_picture *r=NULL,*s=NULL;kvz_frame_info inf;require(a->encoder_encode(e,p,&b,&len,&r,&s,&inf));if(p)a->picture_free(p);if(r){++frames;require(s!=NULL);a->picture_free(r);a->picture_free(s);}bytes+=len;if(b)a->chunk_free(b);}
 require(frames==1&&bytes>0);require(kvz_joint_intra_get_stats(e,&st)==1);require(st.decisions>0&&st.trials>=350*st.decisions&&st.sse>0);kvz_joint_intra_stats_t same={0};require(kvz_joint_intra_get_stats(e,&same)==1);require(st.decisions==same.decisions&&st.trials==same.trials&&st.sse==same.sse);
 a->encoder_close(e);a->config_destroy(c);puts("JOINT_CONSUMER_COMPLETE");return 0;
}
