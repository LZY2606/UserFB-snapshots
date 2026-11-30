#include <fstream>
#include <string>
#include <cstdio>
int main(int argc,char**argv){if(argc!=2)return 1;std::ifstream in(argv[1],std::ios::binary);std::string m;unsigned w=0,h=0,max=0;in>>m>>w>>h>>max;in.get();if(m!="P6"||w<16||h<12||w>256||h>256||max!=255)return 2;unsigned white=0,black=0;for(unsigned i=0;i<w*h;++i){unsigned char p[3];in.read(reinterpret_cast<char*>(p),3);if(in.gcount()!=3||p[0]!=p[1]||p[1]!=p[2]||(p[0]!=0&&p[0]!=255))return 3;if(p[0])++white;else ++black;}char c;if(in.get(c)||white==0||black==0)return 4;std::puts("FRESH_TEXTURE_PPM_OK");return 0;}
