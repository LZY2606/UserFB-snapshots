// Narrow execution bridge for the fixed scalar-input/vec4-output consumer.
// It retains generated function bodies; it does not evaluate the HLSL input.
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
int main(int argc,char**argv) {
    if(argc!=3)return 2;
    std::ifstream in(argv[1]);std::ofstream out(argv[2]);if(!in||!out)return 3;
    out<<"#include <cmath>\n#include <cstdio>\nstruct vec4 {float x,y,z,w;vec4(float a,float b,float c,float d):x(a),y(b),z(c),w(d){} explicit vec4(float a):x(a),y(a),z(a),w(a){} vec4():vec4(0){} };\n#define main slice_entry\n";
    std::string line;bool body=false,wrapper=false;size_t lines=0;
    while(std::getline(in,line)) {
        auto start=line.find_first_not_of(" \t\r");if(start==std::string::npos)continue;
        std::string trimmed=line.substr(start);
        if(trimmed.rfind("#line",0)==0){body=true;continue;}
        if(!body||trimmed[0]=='#')continue;
        if(trimmed.rfind("void main()",0)==0){wrapper=true;break;}
        // Existing generators emit plain scalar helper parameters for this case.
        // Accept equivalent in/const spelling, but never replace expressions.
        for(const char* word:{"in ","const "}) {
            size_t pos=0;std::string token=word;
            while((pos=line.find(token,pos))!=std::string::npos) {
                if(pos==0||line[pos-1]=='('||line[pos-1]==','||line[pos-1]==' ')line.erase(pos,token.size());else pos+=token.size();
            }
        }
        out<<line<<'\n';++lines;
    }
    if(!body||!wrapper||!lines)return 4;
    out<<"\n#undef main\nint main(){vec4 v=slice_entry(3.0f);float got[4]={v.x,v.y,v.z,v.w};float want[4]={6,0,0,0};for(int i=0;i<4;++i){if(!std::isfinite(got[i])||std::fabs(got[i]-want[i])>1e-5f){std::fprintf(stderr,\"SLICE_VALUE_REJECT lane=%d value=%g\\n\",i,(double)got[i]);return 31;}}std::puts(\"SLICE_VALUE_OK 6 0 0 0\");return 0;}\n";
    out.close();return out?0:5;
}
