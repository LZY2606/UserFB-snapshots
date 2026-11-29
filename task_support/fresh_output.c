#include <stdio.h>
#include <math.h>
int main(int argc,char**argv){FILE*f;float x;size_t n=0,nz=0;if(argc!=2||(f=fopen(argv[1],"rb"))==NULL)return 1;while(fread(&x,sizeof x,1,f)==1){if(!isfinite(x))return 2;n++;if(x)nz++;}if(ferror(f)||ftell(f)%4||n<960||n%480||!nz)return 3;if(fclose(f))return 4;printf("FRESH_MONO_F32 samples=%lu\n",(unsigned long)n);return 0;}
