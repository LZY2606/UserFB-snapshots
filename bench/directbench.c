
#include <stdio.h>
#include <stdlib.h>
#include <zlib.h>
#include <unistd.h>
int main(int argc,char**argv){
 gzFile fp=gzopen(argv[1],"r"); gzbuffer(fp,1<<17);
 static char b[1<<16]; long n,tot=0;
 if(gzdirect(fp)){ /* uncompressed: bypass zlib */
   while((n=gzread(fp,b,sizeof b))>0) tot+=n;
 } else { while((n=gzread(fp,b,sizeof b))>0) tot+=n; }
 gzclose(fp); fprintf(stderr,"%ld\n",tot); return 0;
}
