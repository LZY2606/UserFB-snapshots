/* Ordinary production smoke; no independent lattice oracle. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "gsm.h"
#include "private.h"
int main(void) {
    gsm enc=gsm_create(),dec=gsm_create();
    gsm_signal in[160],out[160];
    gsm_byte packet[33];
    uint64_t digest=1469598103934665603ULL;
    long long energy=0;
    int f,i;
    if(!enc || !dec) return 2;
    for(f=0;f<8;f++) {
        for(i=0;i<160;i++) {int n=f*160+i;in[i]=(gsm_signal)((n%47<23?2100:-1700)+(n*137%1801)-900);}
        gsm_encode(enc,in,packet);
        if((packet[0]>>4)!=GSM_MAGIC || gsm_decode(dec,packet,out)!=0) return 3;
        for(i=0;i<160;i++) {
            if((out[i]&7)!=0) return 4;
            energy+=(long long)out[i]*out[i];
            digest^=(uint16_t)out[i];digest*=1099511628211ULL;
        }
        if(((struct gsm_state*)dec)->j!=0 && ((struct gsm_state*)dec)->j!=1) return 5;
    }
    if(!energy) return 6;
    printf("GSM_BASELINE frames=8 packets=8 samples=1280 energy=%lld digest=%llu msr=%d\n",energy,(unsigned long long)digest,((struct gsm_state*)dec)->msr);
    gsm_destroy(enc);gsm_destroy(dec);return 0;
}
