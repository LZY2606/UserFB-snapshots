#include "laszip_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// usage: gen out.laz format npoints chunk
int main(int argc,char**argv){
  const char*out=argv[1]; int fmt=atoi(argv[2]); long n=atol(argv[3]); int chunk=argc>4?atoi(argv[4]):50000;
  laszip_POINTER w; laszip_create(&w);
  laszip_header* h; laszip_get_header_pointer(w,&h);
  h->version_major=1; h->version_minor=fmt>5?4:2; h->header_size=fmt>5?375:227; h->offset_to_point_data=h->header_size;
  h->point_data_format=fmt;
  int sizes[]={20,28,26,34,57,63,30,36,38,59,67};
  h->point_data_record_length=sizes[fmt];
  h->x_scale_factor=h->y_scale_factor=h->z_scale_factor=0.01;
  if(fmt>5){h->extended_number_of_point_records=n;} else h->number_of_point_records=(unsigned)n;
  if(chunk!=50000) laszip_set_chunk_size(w,chunk);
  if(laszip_open_writer(w,out,1)){char*e;laszip_get_error(w,&e);fprintf(stderr,"%s\n",e);return 1;}
  laszip_point* p; laszip_get_point_pointer(w,&p);
  unsigned s=12345;
  for(long i=0;i<n;i++){ s=s*1103515245+12345;
    if(argc>5){p->X=(i&1)?2140000000-(int)(s%1000):-2140000000+(int)(s%777); p->Y=(i%3==0)?-2147483000:2147483000; p->gps_time=(i&1)?1e9:-1e9;} else {p->X=(int)(i*7 + (s>>20)%50); p->Y=(int)((s>>8)%100000);} p->Z=(int)((i/100)%3000);
    p->intensity=(s>>3)&1023; p->return_number=1; p->number_of_returns=1;
    if(fmt>5){p->extended_return_number=1+(s>>5)%3; p->extended_number_of_returns=3; p->extended_classification=(s>>9)%20; p->extended_scanner_channel=(s>>13)&3;}
    p->classification=(s>>9)%20; if(argc<=5) p->gps_time=i*0.001; p->rgb[0]=s&0xffff;p->rgb[1]=(s>>4)&0xffff;p->rgb[2]=(s>>8)&0xffff;p->rgb[3]=(s>>2)&0xffff;
    p->point_source_ID=(s>>17)&7;
    laszip_write_point(w);
  }
  laszip_close_writer(w); laszip_destroy(w); return 0;
}
