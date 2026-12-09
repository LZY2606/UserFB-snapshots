#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "fitsio.h"
/* mkimg out.fits bitpix nx ny sigma: write a RICE_1 tile-compressed test image */
int main(int argc,char**argv){
  fitsfile*f; int st=0; int bitpix=atoi(argv[2]); long nx=atol(argv[3]), ny=atol(argv[4]); double sig=atof(argv[5]);
  long naxes[2]={nx,ny}; char name[512]; snprintf(name,sizeof name,"!%s",argv[1]);
  fits_create_file(&f,name,&st); fits_set_compression_type(f,RICE_1,&st);
  fits_create_img(f,bitpix,2,naxes,&st);
  int *buf=malloc(sizeof(int)*nx*ny); srand(7);
  for(long i=0;i<nx*ny;i++){ double u=(rand()+1.0)/(RAND_MAX+2.0),v=(rand()+1.0)/(RAND_MAX+2.0); double g=sqrt(-2*log(u))*cos(6.2831853*v); long x=i%nx,y=i/nx; double s=1000+200*sin(x*0.01)*cos(y*0.013)+sig*g; if(bitpix==8){s=s/10; if(s<0)s=0; if(s>255)s=255;} buf[i]=(int)s; }
  if(bitpix==16){short*q=malloc(2*nx*ny);for(long i=0;i<nx*ny;i++)q[i]=buf[i];fits_write_img(f,TSHORT,1,nx*ny,q,&st);}
  else if(bitpix==8){unsigned char*q=malloc(nx*ny);for(long i=0;i<nx*ny;i++)q[i]=buf[i];fits_write_img(f,TBYTE,1,nx*ny,q,&st);}
  else fits_write_img(f,TINT,1,nx*ny,buf,&st); fits_close_file(f,&st); if(st){fits_report_error(stderr,st);return 1;} return 0; }
