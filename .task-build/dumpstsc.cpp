#include <cstdio>
#include <cstdint>
#include <vector>
static uint32_t be32(const uint8_t*p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
int main(int c,char**v){
 FILE*f=fopen(v[1],"rb"); fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
 std::vector<uint8_t> d(n); fread(&d[0],1,n,f); fclose(f);
 for(long i=4;i+8<=n;i++){
   if(d[i]=='s'&&d[i+1]=='t'&&d[i+2]=='s'&&d[i+3]=='c'){
     uint32_t cnt=be32(&d[i+8]);
     printf("stsc count=%u\n",cnt);
     for(uint32_t k=0;k<cnt;k++){uint32_t a=be32(&d[i+12+k*12]);uint32_t b=be32(&d[i+16+k*12]);printf(" firstChunk=%u samplesPerChunk=%u\n",a,b);}
   }
 }
 return 0;
}
