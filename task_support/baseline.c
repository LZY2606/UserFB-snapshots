#include <stdint.h>
#include "libaften/aften.h"
#include "vendor/a52dec/include/a52.h"
#include "vendor/a52dec/liba52/a52_internal.h"
#include <math.h>
#include <assert.h>
#include <stdio.h>
int main(void) {
    AftenContext e; aften_set_defaults(&e);
    e.channels=2;e.acmod=A52_ACMOD_STEREO;e.lfe=0;e.samplerate=48000;
    e.sample_format=A52_SAMPLE_FMT_FLT;e.params.bitrate=192;e.params.bwcode=60;
    e.params.use_rematrixing=0;e.params.dynrng_profile=DYNRNG_PROFILE_NONE;
    e.system.n_threads=1;assert(aften_encode_init(&e)==0);
    a52_state_t *d=a52_init(0);assert(d);
    unsigned char packet[A52_MAX_CODED_FRAME_SIZE+16]={0};
    float pcm[1536*2];double energy=0;int frames=0,blocks=0,coupled=0;
    FILE *f=fopen(".task-build/baseline.ac3","wb");assert(f);
    for(int frame=0;frame<8;frame++) {
        for(int i=0;i<1536;i++){
            double t=(frame*1536+i)/48000.0;
            pcm[2*i]=(float)(.15*sin(2*3.141592653589793*1000*t)+.1*sin(2*3.141592653589793*6000*t));
            pcm[2*i+1]=(float)(.6*pcm[2*i]);
        }
        int bytes=aften_encode_frame(&e,packet,pcm,1536);assert(bytes==768);
        assert(fwrite(packet,1,bytes,f)==(size_t)bytes);
        int flags=0,sr=0,br=0;assert(a52_syncinfo(packet,&flags,&sr,&br)==bytes);
        assert(sr==48000&&br==192000);flags=A52_STEREO;sample_t level=1;
        assert(a52_frame(d,packet,&flags,&level,0)==0);a52_dynrng(d,NULL,NULL);
        for(int b=0;b<6;b++){
            assert(a52_block(d)==0);coupled+=!!d->chincpl;blocks++;
            sample_t *v=a52_samples(d);
            for(int i=0;i<512;i++){assert(isfinite(v[i]));energy+=(double)v[i]*v[i];}
        }
        frames++;
    }
    assert(fclose(f)==0);assert(aften_encode_close(&e)==0);a52_free(d);
    double rms=sqrt(energy/(blocks*512));assert(rms>.02&&rms<.5);assert(coupled==0);
    printf("BASELINE_AFTEN frames=%d blocks=%d coupled=%d frame_bytes=768 rms=%.6f\n",frames,blocks,coupled,rms);
    return 0;
}
