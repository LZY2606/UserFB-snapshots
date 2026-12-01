#include "src/alpha_tape.hpp"
#include <fstream>
#include <cmath>
#include <cstdio>
#include <string>
int main(int n,char**v){if(n!=2)return 2;std::string d=v[1];std::ifstream f(d+"/capture.bin",std::ios::binary);char magic[8];f.read(magic,8);if(!f||std::string(magic,8)!="ALPHATP1")return 3;f.seekg(0);auto t=canvas_ity::AlphaTape::load(f);if(t.parameters().size()!=2||!t.width()||!t.height())return 4;if(t.width()>4096||t.height()>4096||t.width()*t.height()>4194304)return 12;
const size_t image_count=t.width()*t.height()*4,parameter_count=t.parameters().size();
auto r=t.evaluate(t.parameters(),std::vector<double>(image_count,1));
if(r.image.size()!=image_count){std::fputs("ARTIFACT_IMAGE_SIZE_REJECT\n",stderr);return 12;}
if(r.gradient.size()!=parameter_count){std::fputs("ARTIFACT_GRADIENT_SIZE_REJECT\n",stderr);return 13;}
for(double x:r.image)if(!std::isfinite(x))return 5;std::ifstream g(d+"/gradients.txt");for(size_t i=0;i<parameter_count;i++){double x=r.gradient[i],y;if(!std::isfinite(x)||!(g>>y)||!std::isfinite(y)||std::fabs(x-y)>1e-5*(1+std::fabs(x)))return 6;}std::string extra;if(g>>extra)return 7;for(auto name:{"record.ppm","replay.ppm"}){std::ifstream p(d+"/"+name,std::ios::binary);std::string magic;size_t w,h;unsigned max;if(!(p>>magic>>w>>h>>max)||magic!="P6"||w!=t.width()||h!=t.height()||max!=255)return 8;char c;p.get(c);if(c!='\n'&&c!=' '&&c!='\r')return 9;int first=-1;bool varied=false;for(size_t i=0;i<w*h*3;i++){if(!p.get(c))return 10;unsigned a=(unsigned char)c;if(first<0)first=a;else if(a!=(unsigned)first)varied=true;}if(p.get(c)||!varied)return 11;}std::puts("ARTIFACT_FRESH_OK tape,image,gradients");return 0;}
