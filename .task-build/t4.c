#include <stdio.h>
#include "balow.h"
int main(){
  // mixed positive and negative like real spectrum
  float x[8]={454.f,-454.f,31.f,-31.f,100.f,-100.f,0.5f,-0.5f};
  float y[8];
  vect_fpow34(x,y,8);
  for(int i=0;i<8;i++)printf("x=%8.2f x34=%8.4f\n",x[i],y[i]);
  return 0;
}
