#include <fstream>
#include <cmath>
#include <iostream>
int main(int argc,char**argv){if(argc!=2)return 2;std::ifstream in(argv[1],std::ios::binary);if(!in)return 3;double x,energy=0;size_t n=0;while(in.read(reinterpret_cast<char*>(&x),sizeof x)){if(!std::isfinite(x)){std::cerr<<"ARTIFACT_NONFINITE\n";return 4;}energy+=x*x;++n;}if(in.gcount()||!n||!std::isfinite(energy)||energy<=0)return 5;std::cout<<"EXAMPLE_FRESH_OK samples="<<n<<'\n';}
