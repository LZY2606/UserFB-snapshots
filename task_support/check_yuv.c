#include <stdio.h>
int main(int argc,char **argv) {
  if(argc!=2) return 2;
  FILE *f=fopen(argv[1],"rb"); if(!f) return 3;
  size_t n=0; int c;
  while((c=fgetc(f))!=EOF) { if(c!=0) { fclose(f); return 4; } ++n; }
  int err=ferror(f); if(fclose(f) || err || n!=768) return 5;
  puts("SP_EXAMPLE fresh_bytes=768 zero_samples=768"); return 0;
}
