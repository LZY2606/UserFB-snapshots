#include "gemsiv/arcball/BallInertia.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static double gap(HMatrix a,HMatrix b) {
    double total=0;
    for(int i=0;i<4;i++) for(int j=0;j<4;j++) total+=fabs((double)a[i][j]-b[i][j]);
    return total;
}

static BallInertia *gesture(BallData *b) {
    HVect center={0,0,0,0}, first={.12f,.04f,0,0}, last={.24f,.08f,0,0};
    Ball_Init(b); Ball_Place(b,center,1);
    BallInertia *a=BallInertiaCreate(b,3);
    assert(a);
    assert(BallInertiaBegin(a,0,center));
    assert(BallInertiaSample(a,.02,first));
    assert(BallInertiaSample(a,.04,last));
    assert(BallInertiaEnd(a,.05));
    return a;
}

int main(void) {
    BallData aa={0},bb={0};
    BallInertia *a=gesture(&aa), *b=gesture(&bb);
    HMatrix released,one,split,after;
    Ball_Value(&aa,released);
    assert(BallInertiaTick(a,.20));
    assert(BallInertiaTick(b,.10) && BallInertiaTick(b,.15) && BallInertiaTick(b,.20));
    Ball_Value(&aa,one); Ball_Value(&bb,split);
    assert(gap(released,one)>.1 && gap(one,split)<3e-5);
    assert(!BallInertiaTick(a,.19));
    Ball_Value(&aa,after); assert(gap(one,after)<1e-7);
    assert(BallInertiaInterrupt(a,.20) && BallInertiaTick(a,.5));
    Ball_Value(&aa,after); assert(gap(one,after)<1e-7);
    BallInertiaDestroy(a); BallInertiaDestroy(b);
    puts("FIXED_CONSUMER Arcball moves, composes by elapsed time, rejects backwards and stops");
}
