#include <fstream>
#include <string>
#include <vector>
#include <iostream>
int main(int argc,char**argv){if(argc!=3)return 1;std::vector<char> prior;
for(int k=1;k<3;++k){std::ifstream s(argv[k],std::ios::binary);std::string p;unsigned w=0,h=0,m=0;if(!(s>>p>>w>>h>>m)||p!="P6"||!w||!h||w>2048||h>2048||m!=255)return 2;char c;s.get(c);if(c!='\n'&&c!=' '&&c!='\r')return 3;std::vector<char>b(3*w*h);if(!s.read(b.data(),b.size()))return 4; if(k==1)prior=b;else if(b==prior)return 5;}std::cout<<"EXAMPLE fresh distinct P6 pair\n";}
