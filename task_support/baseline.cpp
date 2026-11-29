#include <cstdio>
#include <vector>
#include "aribcaption/aribcaption.hpp"
#include "lodepng.h"
#include "bitmap_fixture.h"
int main(){using namespace aribcaption;
 lodepng::State st;st.decoder.color_convert=0;std::vector<unsigned char> ix;unsigned w=0,h=0;
 unsigned e=lodepng::decode(ix,w,h,st,bitmap_png,sizeof(bitmap_png));
 if(e||w!=2||h!=1||ix!=std::vector<unsigned char>({0,1})||st.info_png.color.palettesize!=2)return 2;
 Context ctx;Decoder d(ctx);if(!d.Initialize())return 3;
 const std::vector<uint8_t> t={0x9b,0x37,0x20,0x53,0x1c,0x40,0x40,0x0e,0x41,0x42};
 std::vector<uint8_t> u={0x1f,0x20,0,0,(uint8_t)t.size()};u.insert(u.end(),t.begin(),t.end());
 std::vector<uint8_t>b={0,0,0,(uint8_t)u.size()};b.insert(b.end(),u.begin(),u.end());
 std::vector<uint8_t>p={0x80,0xff,0xf0,0x04,0,0,0,(uint8_t)b.size()};p.insert(p.end(),b.begin(),b.end());
 DecodeResult a;if(d.Decode(p.data(),p.size(),1000,a)!=DecodeStatus::kGotCaption||!a.caption)return 4;
 DRCS dr;dr.width=2;dr.height=2;dr.depth=2;dr.depth_bits=1;dr.pixels={0xf0};a.caption->drcs_map[1]=dr;
 unsigned chars=0;for(auto&r:a.caption->regions)for(auto&ch:r.chars){ch.type=CaptionCharType::kDRCS;ch.drcs_code=1;chars++;}
 if(chars!=2)return 5;
 Renderer rr(ctx);if(!rr.Initialize()||!rr.SetFrameSize(960,540))return 6;rr.SetReplaceDRCS(false);rr.SetStrokeWidth(0);
 if(!rr.AppendCaption(*a.caption))return 7;RenderResult out;if(rr.Render(1000,out)==RenderStatus::kError)return 8;
 unsigned long long alpha=0;for(auto&i:out.images)for(int y=0;y<i.height;y++)for(int x=0;x<i.width;x++)alpha+=i.bitmap[y*i.stride+x*4+3];
 if(!alpha)return 9;
 Decoder d2(ctx);if(!d2.Initialize())return 10;DecodeResult missing;auto status=d2.Decode(bitmap_pes,sizeof(bitmap_pes),1000,missing);
 if(status!=DecodeStatus::kNoCaption||missing.caption)return 11;
 printf("BITMAP_BASELINE decoded_chars=%u alpha=%llu png_indices=0,1 bitmap_unit_ignored=1\n",chars,alpha);
 return 0;
}
