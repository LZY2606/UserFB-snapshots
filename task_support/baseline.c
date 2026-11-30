#define QOA_IMPLEMENTATION
#include "qoa.h"
#include <assert.h>
#include <stdio.h>
int main(void) {
    short input[5123*2];
    qoa_desc before={.channels=2,.samplerate=48000,.samples=5123}, after={0};
    for (size_t i=0;i<5123;i++) {
        input[2*i]=(short)(15000-(i%100)*240);
        input[2*i+1]=(short)(-8000+(i%71)*180);
    }
    unsigned int size=0;
    void *bytes=qoa_encode(input,&before,&size);
    assert(bytes && size);
    short *samples=qoa_decode(bytes,size,&after);
    assert(samples && after.samples==5123 && after.channels==2 && samples[10240]!=samples[10241]);
    printf("QOA_BASELINE samples=%u channels=%u\n",after.samples,after.channels);
    free(samples);
    free(bytes);
}
