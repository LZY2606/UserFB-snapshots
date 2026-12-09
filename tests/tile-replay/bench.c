#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include "fitsio.h"
/* bench <reps> <file>...: load each file into memory, decode the whole image <reps> times; prints user CPU seconds and a pixel hash */
static double ut(void){struct rusage r;getrusage(RUSAGE_SELF,&r);return r.ru_utime.tv_sec+r.ru_utime.tv_usec*1e-6;}
int main(int argc,char**argv){ int reps=atoi(argv[1]); double tot=0; unsigned long long h=1469598103934665603ULL;
 for(int a=2;a<argc;a++){ FILE*fp=fopen(argv[a],"rb"); if(!fp) return 3; fseek(fp,0,2); size_t sz=ftell(fp); fseek(fp,0,0); void*mem=malloc(sz); if(fread(mem,1,sz,fp)!=sz) return 3; fclose(fp);
  fitsfile*f; int st=0,anynul,bp; long nx[2]; size_t msz=sz;
  fits_open_memfile(&f,"x",READONLY,&mem,&msz,0,NULL,&st); fits_movabs_hdu(f,2,NULL,&st); fits_get_img_size(f,2,nx,&st); fits_get_img_type(f,&bp,&st);
  long n=nx[0]*nx[1]; int*b=malloc(4*n);
  fits_read_img(f,TINT,1,n,NULL,b,&anynul,&st);
  for(long i=0;i<n;i++){h^=(unsigned)b[i];h*=1099511628211ULL;}
  int dt= bp==8?TBYTE: bp==16?TSHORT:TINT; void*b2=malloc(4*n);
  double t0=ut(); for(int r=0;r<reps;r++) fits_read_img(f,dt,1,n,NULL,b2,&anynul,&st); tot+=ut()-t0;
  fits_close_file(f,&st); if(st){printf("status=%d\n",st);return 0;} free(b); free(b2); free(mem);}
 printf("%.4f %016llx\n",tot,h); return 0;}
