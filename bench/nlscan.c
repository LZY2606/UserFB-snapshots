
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
int main(int argc,char**argv){
 gzFile fp=gzopen(argv[1],"r"); gzbuffer(fp,1<<17);
 static char b[1<<16]; long n; 
 while((n=gzread(fp,b,sizeof b))>0){ char *p=b,*e=b+n;
   while((p=memchr(p,'\n',e-p))) ++p; }
 gzclose(fp); return 0;
}
