/* Fixed public API consumer; no shared-storage implementation. */
#include <SDL3/SDL.h>
#include <stdio.h>
#define REQUIRE(x) do{if(!(x)){fprintf(stderr,"API_CONSUMER_FAIL:%d:%s:%s\n",__LINE__,#x,SDL_GetError());return 1;}}while(0)
int main(void){
 SDL_Surface*s=SDL_CreateSurface(2,1,SDL_PIXELFORMAT_RGBA32);REQUIRE(s);
 SDL_Renderer*r=SDL_CreateSoftwareRenderer(s);REQUIRE(r);
 SDL_Texture*t=SDL_CreateTexture(r,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_STREAMING,4,1);REQUIRE(t);
 Uint8 pixels[16]={255,0,0,255,0,255,0,255,0,0,255,255,255,255,255,255};REQUIRE(SDL_UpdateTexture(t,NULL,pixels,16));
 SDL_Rect region={1,0,2,1};SDL_Texture*v=SDL_CreateTextureView(t,&region);REQUIRE(v);
 float w=0,h=0;REQUIRE(SDL_GetTextureSize(v,&w,&h));REQUIRE(w==2&&h==1);
 SDL_DestroyTexture(t);REQUIRE(SDL_SetTextureBlendMode(v,SDL_BLENDMODE_NONE));REQUIRE(SDL_SetTextureScaleMode(v,SDL_SCALEMODE_NEAREST));
 REQUIRE(SDL_RenderTexture(r,v,NULL,NULL));REQUIRE(SDL_FlushRenderer(r));
 Uint8 cr,cg,cb,ca;REQUIRE(SDL_ReadSurfacePixel(s,0,0,&cr,&cg,&cb,&ca));REQUIRE(cr==0&&cg==255&&cb==0&&ca==255);
 REQUIRE(SDL_ReadSurfacePixel(s,1,0,&cr,&cg,&cb,&ca));REQUIRE(cr==0&&cg==0&&cb==255&&ca==255);
 SDL_DestroyTexture(v);SDL_DestroyRenderer(r);SDL_DestroySurface(s);SDL_Quit();puts("API_CONSUMER_COMPLETE");return 0;
}
