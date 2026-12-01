#include <fstream>
#include <string>
#include <sstream>
#include <algorithm>
int main(int n,char**v){if(n!=2)return 1;std::ifstream f(v[1]);std::string s;if(!std::getline(f,s)||s!="phase,captured_views,full_factorizations,update_rank")return 2;bool a=false,b=false;while(std::getline(f,s)){std::replace(s.begin(),s.end(),',',' ');std::istringstream in(s);std::string p;unsigned long views,factors,rank;if(!(in>>p>>views>>factors>>rank))return 3;if(p=="bake")a=views>0;if(p=="edit")b=views==0&&factors==0&&rank>0;}return !(a&&b);}
