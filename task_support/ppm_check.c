#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int n,char**v){if(n!=2)return 2;FILE*f=fopen(v[1],"rb");if(!f)return 3;char m[3];unsigned w,h,d;if(fscanf(f,"%2s %u %u %u",m,&w,&h,&d)!=4||strcmp(m,"P6")||!w||!h||w>4096||h>4096||d!=255)return 4;int c=fgetc(f);if(c!='\n'&&c!=' '&&c!='\r')return 5;unsigned long count=(unsigned long)w*h*3;int first=-1,var=0;for(unsigned long i=0;i<count;i++){c=fgetc(f);if(c==EOF)return 6;if(first<0)first=c;else if(c!=first)var=1;}if(fgetc(f)!=EOF||!var)return 7;fclose(f);puts("PPM_FRESH_OK");return 0;}
