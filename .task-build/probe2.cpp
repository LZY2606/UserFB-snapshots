#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
#include <string>
static uint32_t rd32(FILE*f){unsigned char b[4]; if(fread(b,1,4,f)!=4) return 0; return (uint32_t(b[0])<<24)|(uint32_t(b[1])<<16)|(uint32_t(b[2])<<8)|b[3];}
static uint64_t rd64(FILE*f){unsigned char b[8]; if(fread(b,1,8,f)!=8) return 0; uint64_t v=0; for(int i=0;i<8;i++) v=(v<<8)|b[i]; return v;}
struct Atom{long off; uint64_t size; std::string type; int depth;};
static std::vector<Atom> atoms;
static bool container(const std::string&t){return t=="moov"||t=="trak"||t=="mdia"||t=="minf"||t=="stbl"||t=="edts"||t=="dinf"||t=="udta"||t=="mvex"||t=="moof"||t=="traf";}
static void walk(FILE*f,long start,long end,int depth){
  long p=start;
  while(p+8<=end){
    fseek(f,p,SEEK_SET); uint32_t sz=rd32(f); unsigned char ty[5]; if(fread(ty,1,4,f)!=4)break; ty[4]=0; std::string t((char*)ty);
    long hdr=8; if(sz==1){ sz=(uint32_t)rd64(f); hdr=16; } if(sz==0) sz=(uint32_t)(end-p);
    atoms.push_back({p,(uint64_t)sz,t,depth});
    if(container(t)) walk(f,p+hdr,p+sz,depth+1);
    if((long)sz<8) break; p+=sz;
  }
}
int main(int argc,char**argv){
  FILE*f=fopen(argv[1],"rb"); if(!f){puts("open fail");return 1;}
  fseek(f,0,SEEK_END); long n=ftell(f); walk(f,0,n,0); fclose(f);
  for(auto&a:atoms){ printf("%*s%s off=%ld size=%llu\n",a.depth*2,"",a.type.c_str(),a.off,(unsigned long long)a.size); }
  return 0;
}
