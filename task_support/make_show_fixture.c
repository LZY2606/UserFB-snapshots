/* Normal fixture construction for the supplied rows8.ivf stream, not a general AV1 writer. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#define NEED(v) do{if(!(v)){fprintf(stderr,"fixture:%d %s\n",__LINE__,#v);exit(1);}}while(0)
static unsigned le32(const unsigned char*p){return p[0]|(unsigned)p[1]<<8|(unsigned)p[2]<<16|(unsigned)p[3]<<24;}
int main(int argc,char**argv){
 NEED(argc==3);FILE *in=fopen(argv[1],"rb"),*out=fopen(argv[2],"wb");NEED(in&&out);
 unsigned char h[32];NEED(fread(h,1,32,in)==32);NEED(!memcmp(h,"DKIF",4)&&le32(h+24)==4);h[24]=5;NEED(fwrite(h,1,32,out)==32);
 for(int f=0;f<4;f++){unsigned char fh[12];NEED(fread(fh,1,12,in)==12);unsigned n=le32(fh);NEED(n>0&&n<1000000);unsigned char*b=malloc(n);NEED(b);NEED(fread(b,1,n,in)==n);NEED(fwrite(fh,1,12,out)==12&&fwrite(b,1,n,out)==n);free(b);}
 NEED(fgetc(in)==EOF);
 /* Last displayed INTER frame refreshes map slot3; its showable flag is true.
    No decoder_model presentation delay or frame_id is enabled in this stream.
    OBU TD: 12 00. OBU FRAME_HEADER: 1a 01, then 1|011|1|000 = b8. */
 const unsigned char fh[12]={5,0,0,0,4,0,0,0,0,0,0,0};const unsigned char packet[5]={0x12,0,0x1a,1,0xb8};
 NEED(fwrite(fh,1,12,out)==12&&fwrite(packet,1,5,out)==5);NEED(!fclose(in)&&!fclose(out));return 0;
}
