#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
static const int frames=16421;
static void put(std::ofstream& f,uint32_t v,int n){for(int j=0;j<n;j++)f.put(char(v>>(8*j)));}
static uint32_t u(const std::vector<unsigned char>& b,size_t p,int n){assert(p+n<=b.size());uint32_t v=0;for(int j=0;j<n;j++)v|=uint32_t(b[p+j])<<(8*j);return v;}
static std::vector<int32_t> read(const std::string& path){std::ifstream f(path.c_str(),std::ios::binary);assert(f.good());std::vector<unsigned char>b((std::istreambuf_iterator<char>(f)),{});assert(b.size()>44);assert(std::string(b.begin(),b.begin()+4)=="RIFF");int ch=0,bits=0,rate=0;size_t dp=0,dn=0;for(size_t p=12;p+8<=b.size();){size_t n=u(b,p+4,4);assert(p+8+n<=b.size());std::string id(b.begin()+p,b.begin()+p+4);if(id=="fmt "){ch=u(b,p+10,2);rate=u(b,p+12,4);bits=u(b,p+22,2);}if(id=="data"){dp=p+8;dn=n;}p+=8+n+(n&1);}assert(ch==2&&rate==44100&&bits==16&&dn==frames*4);std::vector<int32_t>x;for(size_t p=dp;p<dp+dn;p+=2)x.push_back(int16_t(u(b,p,2)));return x;}
int main(int argc,char**argv){assert(argc==3);std::string dir=argv[2];if(std::string(argv[1])=="make"){std::ofstream f((dir+"/signal.wav").c_str(),std::ios::binary);assert(f.good());f.write("RIFF",4);put(f,36+frames*4,4);f.write("WAVEfmt ",8);put(f,16,4);put(f,1,2);put(f,2,2);put(f,44100,4);put(f,176400,4);put(f,4,2);put(f,16,2);f.write("data",4);put(f,frames*4,4);uint32_t rng=9;for(int i=0;i<frames;i++){double amp=(i<6000?9000:3000);int l=int(amp*std::sin(2*3.141592653589793*293*i/44100.0)+2500*std::sin(2*3.141592653589793*881*i/44100.0));int r=int(amp*std::sin(2*3.141592653589793*293*i/44100.0+0.1)+1500*std::sin(2*3.141592653589793*1577*i/44100.0));rng=rng*1664525u+1013904223u;l+=int((rng>>16)%4001)-2000;rng=rng*1664525u+1013904223u;r+=int((rng>>16)%4001)-2000;put(f,uint16_t(l),2);put(f,uint16_t(r),2);}return 0;}
assert(std::string(argv[1])=="check");auto x=read(dir+"/signal.wav"),y=read(dir+"/signal.lossy.wav"),c=read(dir+"/signal.lwcdf.wav");size_t changed=0;int maxerr=0;double mse=0;for(size_t j=0;j<x.size();j++){assert(x[j]==y[j]+c[j]);int e=x[j]-y[j];if(e)changed++;if(std::abs(e)>maxerr)maxerr=std::abs(e);mse+=double(e)*e;}assert(changed>100);assert(maxerr<4096);mse/=x.size();printf("BASELINE_AUDIO frames=%d changed=%zu max_error=%d mse=%.9f\n",frames,changed,maxerr,mse);puts("BASELINE_CORRECTION exact_reconstruction=32842 samples partial_tail=37");return 0;}
