#include "soundpipe.h"
#include <assert.h>
#include <stdio.h>
int main(void){
    sp_data *s;
    sp_delay *d;
    assert(sp_create(&s)==0 && sp_delay_create(&d)==SP_OK);
    s->sr=8000;
    assert(sp_delay_init(s,d,4.0f/8000)==SP_OK);
    SPFLOAT out=0;
    d->feedback=0.5f;
    for(int i=0;i<=8;i++) {
        SPFLOAT in=i==0;
        assert(sp_delay_compute(s,d,&in,&out)==SP_OK);
        assert(out==(i==4 ? 1.0f : i==8 ? 0.5f : 0.0f));
    }
    printf("SOUNDPIPE_BASELINE delay=4 first=1 feedback=%g\n",out);
    sp_delay_destroy(&d); sp_destroy(&s);
}
