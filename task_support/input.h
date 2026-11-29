#ifndef TASK_VAD_INPUT_H
#define TASK_VAD_INPUT_H
#include <stdint.h>
/* 600x20ms: silence, nonperiodic burst, silence, tone, silence, burst,
 * silence. Pure integer input generation; never an expected VAD answer. */
static void task_input(short out[320], int frame) {
    uint32_t rng=0x725ab317u+(uint32_t)frame*3217u;
    int i;
    for(i=0;i<320;i++) {
        int x=0;
        if((frame>=80 && frame<160)||(frame>=400 && frame<460)) {
            rng=rng*1664525u+1013904223u;
            x=(int)(rng>>19)-4096;
            if((i+frame)%61==0) x=10000;
        } else if(frame>=280 && frame<330) {
            x=((i+frame*320)%67<33)?4000:-4000;
        }
        out[i]=(short)x;
    }
}
#endif
