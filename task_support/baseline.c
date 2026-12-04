#include "dumb.h"
#include "fixture.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#define FRAMES 20000
static int render(DUH *duh, int block, short *pcm) {
    DUH_SIGRENDERER *sr=duh_start_sigrenderer(duh,0,2,0);
    DUMB_IT_SIGRENDERER *it;sample_t **scratch=NULL;long scratch_size=0;int n=0;
    assert(sr);it=duh_get_it_sigrenderer(sr);assert(it);
    dumb_it_set_resampling_quality(it,DUMB_RQ_LINEAR);
    while(n<FRAMES){int want=block;if(want>FRAMES-n)want=FRAMES-n;
        long got=duh_render_int(sr,&scratch,&scratch_size,16,0,1.0f,(float)(65536.0/48000),want,pcm+2*n);
        assert(got==want);n+=got;
    }
    printf("order=%d row=%d tempo=%d speed=%d\n",dumb_it_sr_get_current_order(it),dumb_it_sr_get_current_row(it),dumb_it_sr_get_tempo(it),dumb_it_sr_get_speed(it));
    assert(dumb_it_sr_get_current_order(it)==0);
    assert(dumb_it_sr_get_current_row(it)==3);
    assert(dumb_it_sr_get_tempo(it)==125&&dumb_it_sr_get_speed(it)==6);
    destroy_sample_buffer(scratch);duh_end_sigrenderer(sr);return n;
}
int main(void) {
    short *a=calloc(FRAMES*2,sizeof(short)),*b=calloc(FRAMES*2,sizeof(short));
    unsigned long long energy=0;uint64_t hash=1469598103934665603ULL;int i;DUH *duh;
    assert(a&&b);assert(fixture_it(".task-build/music.it")==0);dumb_register_stdfiles();
    duh=dumb_load_it_quick(".task-build/music.it");assert(duh);
    assert(dumb_it_sd_get_n_samples(duh_get_it_sigdata(duh))==1);
    assert(dumb_it_sd_get_n_orders(duh_get_it_sigdata(duh))==3);
    assert(render(duh,FRAMES,a)==FRAMES);assert(render(duh,137,b)==FRAMES);
    for(i=0;i<FRAMES*2;i++){assert(a[i]==b[i]);energy+=(unsigned long long)((long long)a[i]*a[i]);hash=(hash^(unsigned short)a[i])*1099511628211ULL;}
    assert(energy>1000000);assert(a[1000]!=a[1001]);
    printf("BASELINE_COMPLETE frames=%d energy=%llu pcm_hash=%llu chunks=equal\n",FRAMES,energy,(unsigned long long)hash);
    unload_duh(duh);dumb_exit();free(a);free(b);return 0;
}
