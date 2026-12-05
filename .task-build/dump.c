#include <stdio.h>
#include "htable.h"
int main(){
  for(int t=0;t<32;t++){
    int ic=huff_case_table[t].icase, lb=huff_case_table[t].linbits;
    int dims[6]={1,2,4,4,8,16}; int dim=dims[ic];
    int maxv[6]={0,1,3,3,7,15}; int mx=maxv[ic];
    printf("T %d ic %d lb %d dim %d mx %d\n",t,ic,lb,dim,mx);
    // dump pair codebook as code,len for x,y up to mx (tables sized (mx+1)^2)
    BYTE_HUFF_STRUCT *b=(BYTE_HUFF_STRUCT*)huff_case_table[t].table;
    for(int x=0;x<=mx;x++)for(int y=0;y<=mx;y++)
      printf("%d %d %d %d\n",x,y,b[x*(mx+1)+y].code,b[x*(mx+1)+y].len);
  }
  printf("QUADA\n");
  for(int i=0;i<16;i++)printf("%d %d %d\n",i,huff_quada[i].code,huff_quada[i].len);
  return 0;
}
