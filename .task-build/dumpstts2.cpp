#include <cstdio>
#include <cstdint>
#include <vector>
static uint32_t be32(const uint8_t*p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
int main(int c,char**v){
 FILE*f=fopen(v[1],"rb"); fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
 std::vector<uint8_t> d(n); fread(&d[0],1,n,f); fclose(f);
 for(long i=4;i+8<=n;i++){
   if(d[i]=='s'&&d[i+1]=='t'&&d[i+2]=='t'&&d[i+3]=='s'){
     uint32_t sz=be32(&d[i-4]); uint32_t cnt=be32(&d[i+8]);
     printf("stts at %ld size %u count %u\n",i-4,sz,cnt);
     for(uint32_t k=0;k<cnt;k++){ uint32_t c1=be32(&d[i+12+k*8]); uint32_t c2=be32(&d[i+16+k*8]); printf("  count=%u delta=%u\n",c1,c2);}
   }
   if(d[i]=='c'&&d[i+1]=='t'&&d[i+2]=='t'&&d[i+3]=='s'){
     uint32_t sz=be32(&d[i-4]); uint32_t cnt=be32(&d[i+8]);
     printf("ctts at %ld size %u count %u\n",i-4,sz,cnt);
     for(uint32_t k=0;k<cnt;k++){ uint32_t c1=be32(&d[i+12+k*8]); uint32_t c2=be32(&d[i+16+k*8]); printf("  count=%u off=%u\n",c1,c2);}
   }
 }
 return 0;
}
