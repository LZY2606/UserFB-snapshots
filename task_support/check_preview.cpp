#include <cstdio>
#include <string>
int main(int n,char**v){if(n!=2)return 2;FILE*f=fopen(v[1],"rb");if(!f)return 3;std::string h;char line[128];while(fgets(line,sizeof line,f)){h+=line;if(std::string(line)=="ENDHDR\n")break;if(h.size()>512)return 4;}
 if(h!="P7\nWIDTH 960\nHEIGHT 540\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n")return 5;
 unsigned long long sum=0;for(int i=0;i<960*540;i++){for(int k=0;k<4;k++){int c=fgetc(f);if(c==EOF)return 6;if(k==3)sum+=c;}}
 if(fgetc(f)!=EOF||!sum)return 7;fclose(f);puts("PREVIEW_FRESH_OK");return 0;}
