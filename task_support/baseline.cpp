#include "fpng.h"
#include <cassert>
#include <cstdio>
int main(){fpng::fpng_init();unsigned n=0;for(unsigned ch:{3u,4u})for(unsigned dst:{3u,4u})for(unsigned f:{0u,1u,2u}){std::vector<uint8_t> p(17*9*ch);for(unsigned i=0;i<p.size();++i)p[i]=(i*31+i/7)&255;std::vector<uint8_t> enc,out;assert(fpng::fpng_encode_image_to_memory(p.data(),17,9,ch,enc,f));uint32_t w,h,c;assert(fpng::fpng_decode_memory(enc.data(),enc.size(),out,w,h,c,dst)==0);assert(w==17&&h==9&&c==ch);for(unsigned i=0;i<17*9;++i)for(unsigned j=0;j<dst;++j)assert(out[i*dst+j]==(j==3&&ch==3?255:p[i*ch+j]));++n;}printf("FPNG_BASELINE_OK cases=%u\n",n);}
