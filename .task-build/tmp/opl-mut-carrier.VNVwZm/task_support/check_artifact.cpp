#include <cstdio>
#include <cmath>
#include <cstdint>
#include <cstring>
int main(int argc,char**argv){if(argc!=2)return 2;FILE*f=std::fopen(argv[1],"rb");if(!f)return 3;unsigned char b[4];size_t count=0;double energy=0;for(;;){size_t got=std::fread(b,1,4,f);if(!got)break;if(got!=4)return 4;uint32_t u=(uint32_t)b[0]|((uint32_t)b[1]<<8)|((uint32_t)b[2]<<16)|((uint32_t)b[3]<<24);float x;std::memcpy(&x,&u,4);if(!std::isfinite(x)){std::fputs("EXAMPLE_NONFINITE\n",stderr);return 5;}energy+=std::fabs(x);++count;}if(std::ferror(f)||count<512||count%2||energy<=1e-6)return 6;std::fclose(f);std::puts("EXAMPLE_ARTIFACT_OK");return 0;}
