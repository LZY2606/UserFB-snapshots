#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
int main(int argc,char **argv) {
  unsigned char bytes[2056]; float left,right;uint32_t u;FILE *f;int i;double energy=0;
  if(argc!=2 || sizeof(float)!=4 || !(f=fopen(argv[1],"rb"))) return 1;
  if(fread(bytes,1,sizeof(bytes),f)!=sizeof(bytes) || fgetc(f)!=EOF || fclose(f)) return 2;
  for(i=0;i<257;i++) {
    int off=i*8;u=(uint32_t)bytes[off]|(uint32_t)bytes[off+1]<<8|(uint32_t)bytes[off+2]<<16|(uint32_t)bytes[off+3]<<24;memcpy(&left,&u,4);
    off+=4;u=(uint32_t)bytes[off]|(uint32_t)bytes[off+1]<<8|(uint32_t)bytes[off+2]<<16|(uint32_t)bytes[off+3]<<24;memcpy(&right,&u,4);
    if(!isfinite(left) || !isfinite(right)) return 3;energy+=left*left+right*right;
  }
  if(energy<1e-5) return 4;
  printf("DECIMATE_EXAMPLE_OK frames=257 energy=%.6f\n",energy); return 0;
}
