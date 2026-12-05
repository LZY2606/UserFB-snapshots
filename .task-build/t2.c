#include <stdio.h>
#include <math.h>
#include <stdint.h>
// replicate the IEEE vect_fpow34 bit logic standalone
extern const union { unsigned int i; float f; } ab[];
extern const union { unsigned int i; float f; } e34[];
int main(){
  float x[4]={-454.41f,-438.88f,31.99f,18.76f};
  for(int k=0;k<4;k++){
    const unsigned int*px=(const unsigned int*)(x+k);
    union { unsigned int i; float f;} mant = {(px[0] & 0x7FFFFFUL) | (127UL<<23)};
    unsigned int exponent = px[0] >> 19;
    unsigned int e2 = exponent >> (23-19);
    exponent &= 15;
    float y=(mant.f*ab[2*exponent+1].f+ab[2*exponent].f)*e34[e2].f;
    printf("x=%f -> %f (ref %f)\n",x[k],y,powf(fabsf(x[k]),0.75f));
  }
  return 0;
}
