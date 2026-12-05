#include <stdio.h>
#include "balow.h"
int main(){
  float x[6]={-454.41f,-438.88f,31.99f,18.76f,-17.46f,0.002f};
  float y[6];
  vect_fpow34(x,y,6);
  for(int i=0;i<6;i++)printf("x=%10.4f x34=%10.4f\n",x[i],y[i]);
  return 0;
}
