#include <stdio.h>
#include <math.h>
int main(int argc,char**argv){FILE*f;float x;size_t n=0,nonzero=0;if(argc!=2||(f=fopen(argv[1],"rb"))==NULL)return 1;while(fread(&x,sizeof x,1,f)==1){if(!isfinite(x))return 2;n++;if(x!=0)nonzero++;}if(ferror(f)||ftell(f)%8||n<16||n%2||!nonzero)return 3;fclose(f);printf("FRESH_STEREO samples=%lu\n",(unsigned long)n);return 0;}
