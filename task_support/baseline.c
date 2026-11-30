#include <assert.h>
#include <math.h>
#include <stdio.h>
#include "gemsiv/arcball/Ball.h"
int main(void) {
    BallData ball={0};
    HVect center={0,0,0,0}, to={0.5f,0,0,0};
    Ball_Init(&ball);
    Ball_Place(&ball,center,1);
    Ball_Mouse(&ball,center);
    Ball_Update(&ball);
    Ball_BeginDrag(&ball);
    Ball_Mouse(&ball,to);
    Ball_Update(&ball);
    Ball_EndDrag(&ball);
    HMatrix matrix;
    Ball_Value(&ball,matrix);
    assert(fabs(matrix[0][0]-0.5)<1e-5 && fabs(fabs(matrix[0][2])-sqrt(0.75))<1e-5);
    printf("BASELINE Arcball m00=%.3f abs_m02=%.3f\n",matrix[0][0],fabs(matrix[0][2]));
}
