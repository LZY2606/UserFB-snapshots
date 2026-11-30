#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <string.h>
static unsigned char pixel(int f,int p,int x,int y){
 unsigned k=((x/8)+(y/8)*3+f)%5;
 static const unsigned char c[3][5]={{24,65,125,180,230},{71,120,160,191,85},{190,135,90,55,160}};
 return (unsigned char)(c[p][k]+((x*3+y*5+f*7)%19==0 ? 7 : 0));
}
int main(int argc,char **argv){
 if(argc==1){FILE*f=fopen(".task-build/input444.yuv","wb");assert(f);for(int n=0;n<5;n++)for(int p=0;p<3;p++)for(int y=0;y<64;y++)for(int x=0;x<64;x++)assert(fputc(pixel(n,p,x,y),f)!=EOF);assert(!fclose(f));puts("VIDEO_INPUT_OK frames=5 width=64 height=64 format=I444 bytes=61440");return 0;}
 assert(argc==2 && !strcmp(argv[1],"check"));FILE*f=fopen(".task-build/decoded.yuv","rb");assert(f);unsigned long n=0,sum=0;int v;int low=255,high=0;while((v=fgetc(f))!=EOF){n++;sum+=v;if(v<low)low=v;if(v>high)high=v;}fclose(f);assert(n==61440);assert(low<40&&high>200);assert(sum>4000000&&sum<11000000);printf("THOR_PIXELS_OK frames=5 bytes=%lu sum=%lu range=%d..%d\n",n,sum,low,high);return 0;
}
