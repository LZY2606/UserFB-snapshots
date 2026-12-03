#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static FILE *open_in(const char *d,const char *name){char p[4096];if(snprintf(p,sizeof p,"%s/%s",d,name)>=(int)sizeof p)return NULL;return fopen(p,"rb");}
#define REQUIRE(c) do{if(!(c)){fprintf(stderr,"DEMO_FAIL line=%d\n",__LINE__);return 1;}}while(0)
int main(int argc,char **argv){
  REQUIRE(argc==2);
  FILE *in=open_in(argv[1],"input.yuv"),*en=open_in(argv[1],"encoder.yuv"),*de=open_in(argv[1],"decoded.yuv"),*ma=open_in(argv[1],"mask.txt"),*bi=open_in(argv[1],"stream.bit");
  REQUIRE(in&&en&&de&&ma&&bi);char tag[64];int w,h,n;
  REQUIRE(fscanf(ma,"%63s%d%d%d",tag,&w,&h,&n)==4);
  REQUIRE(!strcmp(tag,"THOR_PROTECT_V1")&&w==96&&h==64&&n==6);
  unsigned char masks[6][96];int changes=0;size_t protected_count=0,lossy=0;
  for(int k=0;k<n;k++)for(int i=0;i<96;i++){int v;REQUIRE(fscanf(ma,"%d",&v)==1&&(v==0||v==1));masks[k][i]=(unsigned char)v;if(k&&v!=masks[k-1][i])changes++;}
  int ch;do{ch=fgetc(ma);}while(ch==' '||ch=='\n'||ch=='\r'||ch=='\t');REQUIRE(ch==EOF&&changes>0);
  for(int k=0;k<n;k++)for(int p=0;p<3;p++){
    int pw=p?w/2:w,ph=p?h/2:h,s=p?1:0;
    for(int y=0;y<ph;y++)for(int x=0;x<pw;x++){
      int a=fgetc(in),b=fgetc(en),c=fgetc(de);REQUIRE(a>=0&&b>=0&&c>=0);
      if(b!=c){fprintf(stderr,"DEMO_MISMATCH frame=%d plane=%d x=%d y=%d encoder=%d decoded=%d\n",k,p,x,y,b,c);return 1;}
      if(masks[k][((y<<s)/8)*12+(x<<s)/8]){protected_count++;if(a!=c){fprintf(stderr,"PROTECT_MISMATCH frame=%d plane=%d x=%d y=%d input=%d decoded=%d\n",k,p,x,y,a,c);return 1;}}
      else lossy+=a!=c;
    }
  }
  REQUIRE(fgetc(in)==EOF&&fgetc(en)==EOF&&fgetc(de)==EOF&&protected_count&&lossy);
  unsigned char header[9];REQUIRE(fread(header,1,9,bi)==9);
  const unsigned char magic[5]={0,0,0x54,0x4c,1};REQUIRE(!memcmp(header+4,magic,5));
  fclose(in);fclose(en);fclose(de);fclose(ma);fclose(bi);
  printf("PROTECT_DEMO_OK frames=6 protected_samples=%zu unprotected_changed=%zu mask_changes=%d\n",protected_count,lossy,changes);return 0;
}
