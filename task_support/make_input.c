#include <stdio.h>
#include <stdlib.h>
int main(int argc,char **argv) {
    if(argc!=2)return 2;
    FILE *f=fopen(argv[1],"wb");if(!f)return 3;
    for(unsigned n=0;n<41;n++)for(unsigned p=0;p<3;p++) {
        unsigned side=p?32:64;
        for(unsigned y=0;y<side;y++)for(unsigned x=0;x<side;x++)
            if(fputc((x*3+y*5+n*11+p*43+((x+n)%13)*7)&255,f)==EOF)return 4;
    }
    return fclose(f)?5:0;
}
