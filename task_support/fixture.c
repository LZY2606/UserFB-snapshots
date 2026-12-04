#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int fail(const char *s){fprintf(stderr,"FIXTURE_FAIL %s\n",s);return 1;}
int main(int argc,char **argv){
  const int w=96,h=64,n=6; size_t frame=(size_t)w*h*3/2;
  if(argc==3 && !strcmp(argv[1],"generate")){
    FILE *f=fopen(argv[2],"wb");if(!f)return fail("open input");
    for(int k=0;k<n;k++)for(int p=0;p<3;p++){
      int pw=p?w/2:w,ph=p?h/2:h;
      for(int y=0;y<ph;y++)for(int x=0;x<pw;x++){
        int sx=(x+(p?2:4)*k)%pw;
        int v=32+((sx*3+y*2+p*41)%180);
        if(x>=16 && x<40 && y>=8 && y<32)v=((sx^y^k)&1)?232:24;
        if(x>=pw-16)v=80+((y/8+k)%3)*18;
        if(fputc(v,f)==EOF)return fail("write");
      }
    }
    if(fclose(f))return fail("close");
    printf("FIXTURE_GENERATED width=%d height=%d frames=%d bytes=%zu\n",w,h,n,frame*n);return 0;
  }
  if(argc==6 && !strcmp(argv[1],"compare")){
    FILE *a=fopen(argv[2],"rb"),*b=fopen(argv[3],"rb"),*c=fopen(argv[4],"rb"),*s=fopen(argv[5],"rb");
    if(!a||!b||!c||!s)return fail("open outputs");
    size_t changed=0;
    for(size_t i=0;i<frame*n;i++){
      int x=fgetc(a),y=fgetc(b),z=fgetc(c);
      if(x<0||y<0||z<0)return fail("short YUV");
      if(y!=z)return fail("encoder decoder mismatch");
      changed+=x!=y;
    }
    if(fgetc(a)!=EOF||fgetc(b)!=EOF||fgetc(c)!=EOF||!changed)return fail("length or lossiness");
    unsigned packets=0;size_t bytes=0;
    for(;;){unsigned char len[4];size_t got=fread(len,1,4,s);if(!got)break;
      if(got!=4)return fail("prefix");
      unsigned size=((unsigned)len[0]<<24)|((unsigned)len[1]<<16)|((unsigned)len[2]<<8)|len[3];
      if(!size||size>4000000)return fail("packet size");
      for(unsigned i=0;i<size;i++)if(fgetc(s)==EOF)return fail("short packet");
      bytes+=size+4;packets++;
    }
    if(packets!=n)return fail("packet count");
    fclose(a);fclose(b);fclose(c);fclose(s);
    printf("BASELINE_CODEC_OK width=%d height=%d frames=%d yuv_bytes=%zu packets=%u bitstream_bytes=%zu changed=%zu\n",w,h,n,frame*n,packets,bytes,changed);return 0;
  }
  return fail("usage: generate file | compare input encoder decoded bitstream");
}
