#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
static int token(FILE*f,char*s,size_t n){int c;do{c=fgetc(f);if(c=='#'){while(c!=EOF&&c!='\n')c=fgetc(f);}}while(c!=EOF&&isspace(c));if(c==EOF)return 0;size_t i=0;while(c!=EOF&&!isspace(c)){if(i+1<n)s[i++]=(char)c;c=fgetc(f);}s[i]=0;return 1;}
int main(int argc,char**argv){if(argc!=2)return 2;FILE*f=fopen(argv[1],"rb");if(!f)return 3;char t[64];if(!token(f,t,sizeof t)||strcmp(t,"P6"))return 4;if(!token(f,t,sizeof t))return 5;long w=strtol(t,0,10);if(!token(f,t,sizeof t))return 5;long h=strtol(t,0,10);if(!token(f,t,sizeof t)||strcmp(t,"255")||w<=0||h<=0||w>4096||h>4096)return 6;long n=w*h*3;int nonzero=0;for(long i=0;i<n;i++){int c=fgetc(f);if(c==EOF)return 7;nonzero|=c;}if(!nonzero)return 8;fclose(f);printf("PPM_CONTENT width=%ld height=%ld\n",w,h);return 0;}
