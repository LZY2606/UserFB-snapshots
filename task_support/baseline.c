#include <math.h>
#include <stdio.h>
#include "soundpipe.h"
int main(void) {
    sp_data *sp; sp_sndwarp *warp; sp_ftbl *source, *window;
    sp_create(&sp); sp_srand(sp, 77);
    sp_ftbl_create(sp, &source, 44100);
    sp_ftbl_create(sp, &window, 1024);
    for (int i=0; i<44100; ++i) source->tbl[i] = sin(i*0.13);
    for (int i=0; i<1024; ++i) window->tbl[i] = pow(sin(i*3.14159265/1024),2);
    sp_sndwarp_create(&warp); sp_sndwarp_init(sp,warp, source, window, 4);
    double sum=0; SPFLOAT input=0, wet=0;
    for (int i=0; i<8192; ++i) {
        sp_sndwarp_compute(sp,warp,&input,&wet);
        if (!isfinite(wet)) return 1;
        sum += wet*wet;
    }
    sp_sndwarp_destroy(&warp); sp_ftbl_destroy(&window);
    sp_ftbl_destroy(&source); sp_destroy(&sp);
    if (sum < 10.0) return 2;
    puts("BASELINE_OK");
}
