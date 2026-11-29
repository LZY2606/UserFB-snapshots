#include <cmath>
#include <fstream>
#include <iostream>
int main(int argc,char** argv){
  if(argc!=2)return 2;std::ifstream f(argv[1],std::ios::binary|std::ios::ate);
  auto bytes=f.tellg();if(bytes<2048||bytes%8!=0)return 3;f.seekg(0);
  float v;bool nonzero=false;while(f.read(reinterpret_cast<char*>(&v),sizeof v)){
    if(!std::isfinite(v))return 4;nonzero=nonzero||v!=0;
  }
  if(!f.eof()||!nonzero)return 5;std::cout<<"EXAMPLE_FRESH_FINITE frames="<<bytes/8<<"\n";
}
