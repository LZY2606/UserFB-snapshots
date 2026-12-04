#include <fstream>
#include <cmath>
#include <iostream>
int main(int n,char**v){if(n!=2)return 2;std::ifstream f(v[1],std::ios::binary);if(!f)return 3;float x;double energy=0;size_t count=0;while(f.read((char*)&x,sizeof x)){if(!std::isfinite(x)){std::cerr<<"ARTIFACT_NONFINITE\n";return 4;}energy+=double(x)*x;++count;}if(f.gcount()||!count||!std::isfinite(energy)||energy<=0)return 5;std::cout<<"EXAMPLE_FRESH_OK samples="<<count<<'\n';}
