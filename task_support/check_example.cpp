#include <cmath>
#include <fstream>
#include <iostream>
#include <string>
int main(int argc,char**argv){if(argc!=2)return 41;std::ifstream f(argv[1]);std::string magic;int w=0,h=0;if(!(f>>magic>>w>>h)||magic!="SHARED_EXAMPLE"||w!=2||h!=1)return 42;
const double want[]={13.0/255,2.0/255,4.0/255,1,14.0/255,3.0/255,4.0/255,1};
for(int k=0;k<8;++k){std::string token;if(!(f>>token))return 43;double v=0;try{size_t used=0;v=std::stod(token,&used);if(used!=token.size())return 43;}catch(...){return 43;}if(!std::isfinite(v)){std::cerr<<"EXAMPLE_NONFINITE_REJECT component="<<k<<'\n';return 45;}if(std::abs(v-want[k])>1e-6){std::cerr<<"EXAMPLE_VALUE_REJECT component="<<k<<'\n';return 43;}}
std::string extra;if(f>>extra)return 44;std::cout<<"SHARED_EXAMPLE_FINITE_OK pixels=2\n";}
