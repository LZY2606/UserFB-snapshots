#include "ogg_check.h"
int main(int argc,char **argv) {
  FILE *f; unsigned char *b; long n; int r;
  if(argc!=2 || !(f=fopen(argv[1],"rb"))) return 1;
  if(fseek(f,0,SEEK_END) || (n=ftell(f))<=0 || fseek(f,0,SEEK_SET)) return 2;
  b=malloc(n); if(!b || fread(b,1,n,f)!=(size_t)n || fclose(f)) return 3;
  r=inspect_ogg(b,n,4800); free(b); return r;
}
