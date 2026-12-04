#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstdint>
static void le16(FILE*f,unsigned n){fputc(n&255,f);fputc(n>>8&255,f);}static void le32(FILE*f,unsigned n){le16(f,n);le16(f,n>>16);}
static unsigned bits(const std::vector<unsigned char>&a,size_t&p,int n){unsigned v=0;while(n--){assert(p<a.size()*8);v=v*2+((a[p/8]>>(7-p%8))&1);p++;}return v;}
int main(int argc,char**argv){
 if(argc==1){const int N=44100;FILE*f=fopen(".task-build/input.wav","wb");assert(f);fwrite("RIFF",1,4,f);le32(f,N*4+36);fwrite("WAVEfmt ",1,8,f);le32(f,16);le16(f,1);le16(f,2);le32(f,44100);le32(f,44100*4);le16(f,4);le16(f,16);fwrite("data",1,4,f);le32(f,N*4);
 for(int i=0;i<N;i++)for(int ch=0;ch<2;ch++){double t=i/44100.;double z=5000*std::sin(6.283185307179586*(ch?330:220)*t);int phase=(i+ch*1700)%6500;if(phase<180)z+=15000*std::sin(6.283185307179586*8000*t);int v=(int)z;assert(v>=-32768&&v<=32767);le16(f,(unsigned short)v);}fclose(f);puts("PCM_INPUT_OK frames=44100 channels=2 rate=44100");return 0;}
 assert(argc==2&&!strcmp(argv[1],"check"));FILE*f=fopen(".task-build/baseline.mp3","rb");assert(f);std::vector<unsigned char>a;int c;while((c=fgetc(f))!=EOF)a.push_back(c);fclose(f);
 size_t pos=0;unsigned frames=0,shorts=0,mixed=0,nonzero=0;unsigned prev=0;while(pos+4<=a.size()){
 unsigned h=(unsigned(a[pos])<<24)|(unsigned(a[pos+1])<<16)|(unsigned(a[pos+2])<<8)|a[pos+3];assert((h&0xffe00000)==0xffe00000);assert(((h>>19)&3)==3&&((h>>17)&3)==1);assert(((h>>12)&15)==9&&((h>>10)&3)==0);assert(((h>>6)&3)==0);unsigned len=144000*128/44100+((h>>9)&1);assert(pos+len<=a.size());size_t p=(pos+4)*8;unsigned back=bits(a,p,9);assert(back<=511);(void)prev;bits(a,p,3);bits(a,p,8);unsigned total=0;for(int gr=0;gr<2;gr++)for(int ch=0;ch<2;ch++){
 unsigned plen=bits(a,p,12);total+=plen;bits(a,p,9);bits(a,p,8);bits(a,p,4);unsigned sw=bits(a,p,1);if(sw){unsigned bt=bits(a,p,2);if(bt==2)shorts++;mixed+=bits(a,p,1);bits(a,p,10);bits(a,p,9);}else{bits(a,p,15);bits(a,p,4);bits(a,p,3);}bits(a,p,3);}
 assert(p==(pos+36)*8);assert(total<=8*(len-36+back));nonzero+=total>0;prev=len;frames++;pos+=len;}
 assert(pos==a.size());assert(frames>=38&&frames<=45);assert(shorts>0&&mixed==0&&nonzero>30);printf("HMP3_BASELINE_OK frames=%u short_granules=%u mixed=%u bytes=%zu nonzero_frames=%u\n",frames,shorts,mixed,a.size(),nonzero);
}
