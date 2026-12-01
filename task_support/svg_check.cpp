#include <fstream>
#include <sstream>
#include <regex>
#include <string>
#include <vector>
#include <cmath>
#include <cstdio>
#include <stdexcept>
static std::vector<double> read(const std::string&s,const std::string&phase){
 std::regex tag(R"rx(<polyline\b[^>]*>)rx");
 std::regex attr("data-phase\\s*=\\s*\""+phase+"\"");
 std::regex points(R"rx(points\s*=\s*"([^"]+)")rx");
 unsigned count=0;std::vector<double> out;
 for(auto i=std::sregex_iterator(s.begin(),s.end(),tag);i!=std::sregex_iterator();++i){
  std::string t=i->str();if(!std::regex_search(t,attr))continue;++count;std::smatch m;if(!std::regex_search(t,m,points))throw std::runtime_error("missing SVG points");
  t=m[1];for(char&c:t)if(c==',')c=' ';std::istringstream in(t);double v;while(in>>v){if(!std::isfinite(v))throw std::runtime_error("NONFINITE SVG point");out.push_back(v);}if(!in.eof())throw std::runtime_error("invalid SVG points");
 }
 if(count!=1||out.size()<6||out.size()%2)throw std::runtime_error("missing/empty SVG phase");
 return out;
}
int main(int argc,char**argv){
 if(argc!=2)return 2;std::ifstream in(argv[1]);if(!in)throw std::runtime_error("missing SVG");std::string text((std::istreambuf_iterator<char>(in)),{});
 if(text.find("<svg")==std::string::npos)throw std::runtime_error("not SVG");
 auto before=read(text,"before"),after=read(text,"after");
 if(before==after)throw std::runtime_error("SVG did not change after edit");
 std::printf("EDITABLE_SVG_FRESH before=%zu after=%zu\n",before.size()/2,after.size()/2);
}
