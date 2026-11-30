#include "libde265/de265.h"
#include <cstdio>
#define MUST(x) do { if(!(x)) { std::fprintf(stderr,"API_CONSUMER_FAILURE line=%d expression=%s\n",__LINE__,#x); return 1; } } while(0)
int main() {
 auto* d=de265_new_decoder(); MUST(d);
 MUST(de265_get_picture_parallelism(d)==1);
 MUST(de265_set_picture_parallelism(d,2)==DE265_OK);
 MUST(de265_get_picture_parallelism(d)==2);
 MUST(de265_set_picture_parallelism(d,3)==DE265_ERROR_CODED_PARAMETER_OUT_OF_RANGE);
 MUST(de265_get_picture_parallelism(d)==2);
 de265_reset(d); MUST(de265_get_picture_parallelism(d)==2);
 MUST(de265_set_picture_parallelism(d,1)==DE265_OK);
 MUST(de265_get_picture_parallelism(d)==1);
 MUST(de265_free_decoder(d)==DE265_OK);
 std::puts("API_CONSUMER_COMPLETE");
}
