#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xmp.h"
#include "../src/common.h"
#include "../src/player.h"
#include "../src/mixer.h"
#include "../src/virtual.h"

static int render_old(const char *path, int rate, int interp, int N, short *out){
    xmp_context ox=xmp_create_context();
    if(xmp_load_module(ox,path)!=0){printf("load fail %s\n",path);return 1;}
    xmp_start_player(ox,rate,0); xmp_set_player(ox,XMP_PLAYER_INTERP,interp);
    int r=xmp_play_buffer(ox,out,N*2*2,0);
    xmp_end_player(ox);xmp_release_module(ox);xmp_free_context(ox);
    return r<0?1:0;
}
static int render_timed(const char *path, int rate, int interp, int N, short *out, int mode){
    xmp_context nx=xmp_create_context();
    if(xmp_load_module(nx,path)!=0){printf("load fail timed %s\n",path);return 1;}
    int rc=xmp_start_timed_player(nx,rate,0);
    if(rc){printf("timed start fail %s rc=%d\n",path,rc);return 1;}
    xmp_set_player(nx,XMP_PLAYER_INTERP,interp);
    int got=0,ci=0; int cyc[]={1,17,257};
    while(got<N){ int w;
        if(mode==0) w=N-got; else if(mode==1){w=cyc[ci++%3];} else if(mode==2) w=17; else w=1;
        if(w>N-got)w=N-got;
        int r=xmp_play_timed_buffer(nx,out+got*2,w);
        if(r<0||r!=w){printf("timed play err r=%d w=%d got=%d\n",r,w,got);return 1;}
        got+=r;
    }
    xmp_end_player(nx);xmp_release_module(nx);xmp_free_context(nx);
    return 0;
}
static int cmp(const char*n,const short*a,const short*b,int N){int nd=0,first=-1,i;for(i=0;i<N*2;i++)if(a[i]!=b[i]){if(first<0)first=i;nd++;}printf("%s diffs=%d firstFrame=%d\n",n,nd,first/2);return nd;}
int main(int argc,char**argv){
    const char *path = argc>1?argv[1]:"test-dev/data/bidi_sync.it";
    int N=3000, interp=XMP_INTERP_LINEAR, rate=44100;
    static short old[6000*2], big[6000*2], cyc[6000*2], f17[6000*2], f1[6000*2];
    render_old(path,rate,interp,N,old);
    render_timed(path,rate,interp,N,big,0);
    render_timed(path,rate,interp,N,cyc,1);
    render_timed(path,rate,interp,N,f17,2);
    render_timed(path,rate,interp,N,f1,3);
    cmp("OLD vs BIG",old,big,N);
    cmp("OLD vs CYC",old,cyc,N);
    cmp("BIG vs CYC",big,cyc,N);
    cmp("BIG vs 17",big,f17,N);
    cmp("BIG vs 1",big,f1,N);
    return 0;
}
