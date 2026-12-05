#include <stdio.h>
#include "balow.h"
int main(){
  float x[4]={-454.41f,-438.88f,31.99f,18.76f};
  float y[4];
  vect_fpow34(x,y,4);
  for(int i=0;i<4;i++)printf("x=%f x34=%f\n",x[i],y[i]);
  return 0;
}
