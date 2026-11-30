#include "ebur128/ebur128.h"
#include "ebur128/ebur128_dialog.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
static double energy(double lufs){return pow(10.0,(lufs+0.691)/10.0);}
static double lufs(double mean){return 10.0*log10(mean)-0.691;}
int main(void){
    enum { H=4800,W=10 };
    ebur128_dialog *s=ebur128_dialog_create(1,48000,50);
    ebur128_state *base=ebur128_init(1,48000,EBUR128_MODE_I);
    assert(s&&base);
    double pcm[H],e[W];
    unsigned char flags[H];
    size_t bands=0,gated=0;
    double reported=0;
    for(int h=0;h<W;h++){
        double amplitude=h<4 ? 0.37 : h<7 ? 0.011 : 0.13;
        for(int i=0;i<H;i++){
            pcm[i]=amplitude*sin(6.283185307179586*(i+h*H)/47);
            flags[i]=(unsigned char)(h==1||h==3||h==5||h==7);
        }
        if(h==3){
            flags[160]=2;
            assert(ebur128_dialog_add(s,pcm,flags,H)==-1);
            flags[160]=1;
        }
        assert(!ebur128_dialog_add(s,pcm,flags,1733));
        assert(!ebur128_dialog_add(s,pcm+1733,flags+1733,H-1733));
        assert(!ebur128_add_frames_double(base,pcm,H));
        if(h>=3 && h<=8){
            double v=0;
            assert(!ebur128_loudness_momentary(base,&v));
            e[bands++]=energy(v);
        }
        size_t progress=0; assert(!ebur128_dialog_query(s,&reported,&progress,&gated));
        if(h<3)assert(isinf(reported)&&reported<0);
    }
    double absSum=0,sum=0;
    size_t absN=0,wanted=0;
    for(size_t i=0;i<bands;i++)if(lufs(e[i])>=-70){absSum+=e[i];absN++;}
    assert(absN);
    for(size_t i=0;i<bands;i++)if(lufs(e[i])>=-70 && e[i]>=absSum/absN/10.0){sum+=e[i];wanted++;}
    size_t selected=0;
    assert(!ebur128_dialog_query(s,&reported,&selected,&gated));
    assert(selected==bands && gated==wanted && wanted>0);
    assert(fabs(reported-lufs(sum/wanted))<1e-7);
    printf("DIALOG_GATE_OK selected=%zu gated=%zu lufs=%.6f\n",selected,gated,reported);
    ebur128_destroy(&base);ebur128_dialog_destroy(s);
}
