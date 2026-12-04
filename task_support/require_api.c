#include "kvazaar.h"
#include <stdio.h>
#define MUST(x) do { if(!(x)) { fprintf(stderr,"API_CONSUMER_FAILURE line=%d expression=%s\n",__LINE__,#x); return 1; } } while(0)
int main(void){
 const kvz_api *a=kvz_api_get(8);MUST(a);
 kvz_picture *p=a->picture_alloc(320,128);MUST(p);
 MUST(p->tile_split_ctu==0);
 MUST(kvz_picture_set_tile_split(p,2)==1);MUST(p->tile_split_ctu==2);
 MUST(kvz_picture_set_tile_split(p,5)==0);MUST(p->tile_split_ctu==2);
 MUST(kvz_picture_set_tile_split(p,-1)==0);MUST(p->tile_split_ctu==2);
 MUST(kvz_picture_set_tile_split(p,0)==1);MUST(p->tile_split_ctu==0);
 a->picture_free(p);puts("API_CONSUMER_COMPLETE");return 0;
}
