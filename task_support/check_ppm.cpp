#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
int main(int argc,char**argv){
 if(argc<2)return 1;
 std::vector<unsigned char> previous;
 for(int a=1;a<argc;++a){std::ifstream f(argv[a],std::ios::binary);std::string magic;int w=0,h=0,m=0;
  if(!(f>>magic>>w>>h>>m)||magic!="P6"||w!=64||h!=64||m!=255)return 2;
  char sep=0;f.get(sep);if(sep!='\n')return 3;
  std::vector<unsigned char> p(64*64*3);f.read(reinterpret_cast<char*>(p.data()),p.size());
  if(f.gcount()!=static_cast<std::streamsize>(p.size())||f.peek()!=EOF)return 4;
  auto mm=std::minmax_element(p.begin(),p.end());bool varies=false;
  for(size_t k=3;k<p.size();k+=3)if(!std::equal(p.begin(),p.begin()+3,p.begin()+k))varies=true;
  if(!varies)return 5;
  if(!previous.empty()&&previous==p)return 6;previous=p;
  std::cout<<"PPM_FRESH "<<argv[a]<<" min="<<int(*mm.first)<<" max="<<int(*mm.second)<<"\n";
 }
}
