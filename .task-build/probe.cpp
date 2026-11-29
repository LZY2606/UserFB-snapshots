#include <mp4v2/mp4v2.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
struct Atom { char type[5]; unsigned size; long off; };
static std::vector<Atom> scan(const char* path, bool inside){
  std::vector<Atom> out;
  FILE* f=fopen(path,"rb"); if(!f) return out;
  auto walk=[&](long start,long end,auto&& self)->void{
    long p=start;
    while(p+8<=end){
      unsigned sz; char ty[5];
      if(fseek(f,p,SEEK_SET)) break;
      if(fread(&sz,4,1,f)!=1) break;
      if(fread(ty,4,1,f)!=1) break; ty[4]=0;
      long hdr=8;
      if(sz==1){ unsigned long long l; if(fread(&l,8,1,f)!=1) break; sz=(unsigned)l; hdr=16; }
      if(sz==0) sz=(unsigned)(end-p);
      Atom a; strcpy(a.type,ty); a.size=sz; a.off=p; out.push_back(a);
      if(!strcmp(ty,"moov")||!strcmp(ty,"trak")||!strcmp(ty,"mdia")||!strcmp(ty,"minf")||!strcmp(ty,"stbl")||!strcmp(ty,"edts")||!strcmp(ty,"dinf")||!strcmp(ty,"stsd")){
        if(!strcmp(ty,"stsd")) {} else self(p+hdr,p+sz,self);
      } else if(!strcmp(ty,"stsd")) {
        // children after version/flags+count: 8 bytes then entries
        long q=p+hdr+8;
        while(q+8<=p+sz){ unsigned esz; char ety[5]; if(fseek(f,q,SEEK_SET))break; if(fread(&esz,4,1,f)!=1)break; if(fread(ety,4,1,f)!=1)break; ety[4]=0; Atom e; strcpy(e.type,ety); e.size=esz; e.off=q; out.push_back(e); if(esz<8)break; q+=esz; }
      }
      if(sz<8) break;
      p+=sz;
    }
  };
  walk(0, 1<<30, walk);
  fclose(f);
  return out;
}
int main(int argc,char**argv){
  if(argc<2) return 1;
  auto a=scan(argv[1],true);
  for(auto&x:a) printf("%s off=%ld size=%u\n",x.type,x.off,x.size);
  return 0;
}
