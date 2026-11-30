#include <fstream>
#include <iostream>
int main(int argc,char**argv){if(argc!=2)return 2;std::ofstream o(argv[1],std::ios::binary);for(int f=0;f<25;f++)for(int p=0;p<3;p++){int w=p?32:64,h=p?24:48;for(int y=0;y<h;y++)for(int x=0;x<w;x++){unsigned char v=(x*7+y*11+f*13+p*67+((x+f*3)%w<12?61:0))&255;o.put(v);}}if(!o)return 3;std::cout<<"CLIP frames=25 samples=115200\n";}
