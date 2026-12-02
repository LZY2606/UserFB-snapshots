#include <cassert>
#include <cstdio>
#include "rdo_bc_encoder.h"
int main() {
 utils::image_u8 image(8,4);
 for (unsigned y=0;y<4;++y) for (unsigned x=0;x<8;++x) image(x,y).set(x<4?40:200,30,80,255);
 rdo_bc::rdo_bc_params params;
 params.m_dxgi_format=DXGI_FORMAT_BC7_UNORM;
 params.m_status_output=false;
 params.m_rdo_lambda=0.0f;
 rdo_bc::rdo_bc_encoder codec;
 assert(codec.init(image,params)); assert(codec.encode());
 utils::image_u8 decoded; assert(codec.unpack_blocks(decoded));
 std::fprintf(stderr,"decoded blocks=%u red-low=%u red-high=%u alpha=%u\n",codec.get_total_blocks(),decoded(1,1).r,decoded(6,1).r,decoded(6,1).a);
 assert(codec.get_total_blocks()==2 && decoded(1,1).r<50 && decoded(6,1).r>190 && decoded(6,1).a>=250);
 std::puts("BASELINE_OK bc7_blocks=2 decoded_red_classes=2");
}
