#include <stdio.h>
#include <stdlib.h>
int main(int argc,char**argv){if(argc!=2)return 2;FILE*f=fopen(argv[1],"rb");if(!f)return 3;
 int w,h,m;char magic[3];if(fscanf(f,"%2s%d%d%d",magic,&w,&h,&m)!=4||magic[0]!='P'||magic[1]!='5'||w!=320||h!=180||m!=255)return 4;
 if(fgetc(f)!='\n')return 5;unsigned long sum=0;for(int i=0;i<w*h;i++){int c=fgetc(f);if(c==EOF)return 6;sum+=c;}
 if(fgetc(f)!=EOF||!sum)return 7;fclose(f);puts("PREVIEW_FRESH_OK");return 0;}
