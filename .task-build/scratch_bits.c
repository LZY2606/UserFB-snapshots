#include <stdio.h>
#include <string.h>
static void dump(const unsigned char*b,int n,const char*tag){
  printf("%s: ",tag);
  for(int i=0;i<n;i++) printf("%02x ",b[i]);
  printf("\n    ");
  for(int i=0;i<n;i++) printf("%s", (i%4==0)?" ":"");
  printf("\n    ");
  for(int i=0;i<n*8;i++){ printf("%d",(b[i/8]>>(7-(i%8)))&1); if(i%8==7)printf(" "); }
  printf("\n");
}
int main(void){
  unsigned char a[]={0x08,0xca,0x0d,0x88,0x00,0xce,0x18,0x0a,0x20,0x1a,0xb0,0x78,0x60,0x00};
  unsigned char b[]={0x08,0xca,0x0d,0x88,0x00,0xcc,0x02,0x88,0x06,0xac,0x1a,0x18,0x00,0x00};
  dump(a,14,"libvol");
  dump(b,14,"mine");
  return 0;
}
