#include <cstdio>
#include "aribcaption/aribcaption.hpp"
#include "bitmap_fixture.h"
using namespace aribcaption;
static ColorRGBA pixel(const RenderResult&r,int x,int y){
 ColorRGBA p;for(const auto&i:r.images){int xx=x-i.dst_x,yy=y-i.dst_y;
 if(xx>=0&&yy>=0&&xx<i.width&&yy<i.height){const auto*b=&i.bitmap[yy*i.stride+xx*4];if(b[3])p=ColorRGBA(b[0],b[1],b[2],b[3]);}}
 return p;
}
static int reject(const char*s){fprintf(stderr,"%s\n",s);return 21;}
int main(){
 Context ctx;Decoder d(ctx);if(!d.Initialize())return 2;DecodeResult decoded;
 if(d.Decode(bitmap_pes,sizeof bitmap_pes,1000,decoded)!=DecodeStatus::kGotCaption||!decoded.caption)return reject("BITMAP_DECODE_REJECT");
 const auto&c=*decoded.caption;
 if(c.bitmaps.size()!=1||c.paint_order.size()!=1||c.paint_order[0].kind!=CaptionPaintKind::kBitmap||c.paint_order[0].index!=0)return reject("BITMAP_METADATA_REJECT");
 const auto&b=c.bitmaps[0];
 if(b.x!=10||b.y!=10||b.width!=2||b.height!=1||b.indices!=std::vector<uint8_t>({0,1})||b.palette.size()!=2||b.palette[0].u32!=b.palette[1].u32||b.flashing_indices!=std::vector<uint8_t>({1}))return reject("BITMAP_INDICES_REJECT");
 Renderer r(ctx);if(!r.Initialize()||!r.SetFrameSize(960,540)||!r.SetMargins(0,0,0,0)||!r.AppendCaption(c))return 3;
 RenderResult a,z,again;
 if(r.Render(1000,a)==RenderStatus::kError||pixel(a,10,10).a!=255||pixel(a,11,10).a!=255||pixel(a,10,10).r!=255)return reject("BITMAP_NORMAL_REJECT");
 if(r.TryRender(1500)!=RenderStatus::kGotImage)return reject("BITMAP_TRY_REJECT");
 if(r.Render(1500,z)==RenderStatus::kError||pixel(z,10,10).a!=255||pixel(z,11,10).a!=0||z.pts!=1500||z.duration!=500||pixel(a,11,10).a!=255)return reject("BITMAP_PHASE_REJECT");
 if(r.TryRender(1500)!=RenderStatus::kGotImageUnchanged)return reject("BITMAP_CACHE_REJECT");
 r.SetBitmapFlashingEnabled(false);
 if(r.Render(1500,again)==RenderStatus::kError||pixel(again,11,10).a!=255)return reject("BITMAP_SWITCH_REJECT");
 r.SetBitmapFlashingEnabled(true);
 if(r.Render(1500,again)==RenderStatus::kError||pixel(again,11,10).a!=0)return reject("BITMAP_ENABLE_REJECT");
 if(r.Render(1000,again)==RenderStatus::kError||pixel(again,11,10).a!=255)return reject("BITMAP_REVERSE_REJECT");
 puts("BITMAP_CPP_API_OK");return 0;
}
