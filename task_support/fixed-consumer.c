#include "src/jc_voronoi_natural.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

int main(void) {
    const jcv_point points[]={{2,2},{6,2},{6,6},{2,6}};
    const jcv_rect box={{0,0},{8,8}};
    jcv_natural *n=jcv_natural_create(points,4,&box);
    assert(n!=NULL);
    jcv_natural_weight values[4];
    int count=-1;
    assert(jcv_natural_weights(n,(jcv_point){4,4},values,4,&count));
    assert(count==4);
    for(int i=0;i<4;i++) assert(values[i].site==i && fabs(values[i].weight-.25)<1e-5);
    assert(jcv_natural_weights(n,points[2],values,4,&count));
    assert(count==1 && values[0].site==2 && values[0].weight==1);
    assert(!jcv_natural_weights(n,(jcv_point){1,1},values,4,&count));
    assert(count==1 && values[0].site==2 && values[0].weight==1);
    jcv_natural_destroy(n);
    puts("FIXED_CONSUMER jc_voronoi symmetric=quarter exact=one edge=unsupported");
}
