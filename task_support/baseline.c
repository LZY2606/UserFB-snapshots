#include <SDL3/SDL.h>
#include <stdio.h>
#define OK(x) do{if(!(x)){fprintf(stderr,"BASE_FAIL:%d:%s:%s\n",__LINE__,#x,SDL_GetError());return 1;}}while(0)
static int check(SDL_Surface*s,int x,int y,int rr,int gg,int bb){Uint8 r,g,b,a;if(!SDL_ReadSurfacePixel(s,x,y,&r,&g,&b,&a))return 0;return r==rr&&g==gg&&b==bb&&a==255;}
int main(void){
 SDL_Surface*s=SDL_CreateSurface(8,4,SDL_PIXELFORMAT_RGBA32);OK(s);
 SDL_Renderer*r=SDL_CreateSoftwareRenderer(s);OK(r);
 SDL_Texture*t=SDL_CreateTexture(r,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_STREAMING,2,2);OK(t);
 Uint8 red[16]={255,0,0,255,255,0,0,255,255,0,0,255,255,0,0,255};
 Uint8 blue[16]={0,0,255,255,0,0,255,255,0,0,255,255,0,0,255,255};
 OK(SDL_UpdateTexture(t,NULL,red,8));OK(SDL_SetTextureBlendMode(t,SDL_BLENDMODE_NONE));OK(SDL_SetTextureScaleMode(t,SDL_SCALEMODE_NEAREST));
 SDL_FRect left={0,0,4,4},right={4,0,4,4};
 OK(SDL_RenderTexture(r,t,NULL,&left));OK(SDL_UpdateTexture(t,NULL,blue,8));OK(SDL_RenderTexture(r,t,NULL,&right));OK(SDL_FlushRenderer(r));
 OK(check(s,1,1,255,0,0));OK(check(s,6,1,0,0,255));puts("BASE queue_update old=red new=blue");
 void*p;int pitch;OK(SDL_LockTexture(t,NULL,&p,&pitch));for(int y=0;y<2;++y)for(int x=0;x<2;++x){Uint8*d=(Uint8*)p+y*pitch+x*4;d[0]=0;d[1]=255;d[2]=0;d[3]=255;}SDL_UnlockTexture(t);
 OK(SDL_RenderTexture(r,t,NULL,&left));OK(SDL_FlushRenderer(r));OK(check(s,1,1,0,255,0));puts("BASE streaming_lock=green");
 SDL_Texture*target=SDL_CreateTexture(r,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_TARGET,2,2);OK(target);
 OK(SDL_SetRenderTarget(r,target));OK(SDL_SetRenderDrawColor(r,17,33,65,255));OK(SDL_RenderClear(r));OK(SDL_SetRenderTarget(r,NULL));
 OK(SDL_SetTextureBlendMode(target,SDL_BLENDMODE_NONE));OK(SDL_RenderTexture(r,target,NULL,&right));OK(SDL_FlushRenderer(r));OK(check(s,6,1,17,33,65));puts("BASE target_sample=17,33,65");
 SDL_DestroyTexture(t);SDL_DestroyTexture(target);SDL_DestroyRenderer(r);SDL_DestroySurface(s);SDL_Quit();puts("BASELINE_COMPLETE");return 0;
}
