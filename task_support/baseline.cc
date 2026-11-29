#include "libde265/de265.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <vector>
struct result {
  unsigned frames=0; uint64_t bytes=0,hash=UINT64_C(14695981039346656037);
  int width=0,height=0;
};
static bool drain(de265_decoder_context *ctx,result &r) {
  while(const de265_image *img=de265_get_next_picture(ctx)) {
    int w=de265_get_image_width(img,0),h=de265_get_image_height(img,0);
    if(w<=0 || h<=0 || (r.frames && (w!=r.width || h!=r.height))) return false;
    r.width=w; r.height=h;
    for(int c=0;c<3;++c) {
      int stride=0,cw=de265_get_image_width(img,c),ch=de265_get_image_height(img,c);
      const uint8_t *p=de265_get_image_plane(img,c,&stride);
      if(!p || cw<=0 || ch<=0 || de265_get_bits_per_pixel(img,c)!=8 || stride<cw) return false;
      for(int y=0;y<ch;++y) for(int x=0;x<cw;++x) {
        r.hash=(r.hash^p[y*stride+x])*UINT64_C(1099511628211); ++r.bytes;
      }
    }
    ++r.frames;
  }
  return true;
}
static bool pump(de265_decoder_context *ctx,result &r) {
  int more=1; unsigned watchdog=0;
  while(more && ++watchdog<10000) {
    de265_error e=de265_decode(ctx,&more);
    if(!drain(ctx,r)) return false;
    if(e==DE265_ERROR_WAITING_FOR_INPUT_DATA) return true;
    if(!de265_isOK(e)) { std::fprintf(stderr,"decode_error=%d\n",int(e)); return false; }
  }
  return watchdog<10000;
}
static bool decode(de265_decoder_context *ctx,const std::vector<char> &data,size_t chunk,result &r) {
  for(size_t pos=0;pos<data.size();) {
    size_t n=std::min(chunk,data.size()-pos);
    if(de265_push_data(ctx,data.data()+pos,int(n),0,nullptr)!=DE265_OK || !pump(ctx,r)) return false;
    pos+=n;
  }
  return de265_flush_data(ctx)==DE265_OK && pump(ctx,r) && r.frames>0;
}
int main() {
  std::ifstream f("testdata/girlshy.h265",std::ios::binary);
  std::vector<char> data((std::istreambuf_iterator<char>(f)),{});
  if(data.empty() || f.bad()) return 2;
  de265_decoder_context *ctx=de265_new_decoder(); if(!ctx) return 3;
  result whole,split;
  if(!decode(ctx,data,data.size(),whole)) return 4;
  de265_reset(ctx);
  if(!decode(ctx,data,17,split)) return 5;
  if(whole.frames!=split.frames || whole.bytes!=split.bytes || whole.hash!=split.hash) return 6;
  if(de265_free_decoder(ctx)!=DE265_OK) return 7;
  std::printf("DE265_BASELINE frames=%u size=%dx%d bytes=%llu fnv64=%016llx reset_fragment=equal\n",
     whole.frames,whole.width,whole.height,(unsigned long long)whole.bytes,(unsigned long long)whole.hash);
}
