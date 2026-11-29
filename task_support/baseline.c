#include "enc_if.h"
#include "task_support/input.h"
#include <stdio.h>
#include <stdlib.h>
int main(void) {
    const int sizes[16]={18,24,33,37,41,47,51,59,61,6,0,0,0,0,1,1};
    unsigned counts[16]={0};
    unsigned long checksum=0;
    void *s=E_IF_init();
    short pcm[320]; unsigned char data[128];
    int f,n,k,ft;
    if(!s) return 1;
    for(f=0;f<600;f++) {
        task_input(pcm,f);
        n=E_IF_encode(s,2,pcm,data,1);
        if(n<1||n>128) return 2;
        ft=(data[0]>>3)&15;
        if(n!=sizes[ft]) return 3;
        ++counts[ft];
        for(k=0;k<n;k++) checksum=checksum*33u+data[k];
    }
    E_IF_exit(s);
    if(!counts[2]||!counts[9]||!counts[15]) return 4;
    printf("PRODUCTION_AMRWB frames=600 speech=%u sid=%u no_data=%u checksum=%lu\n",
           counts[2],counts[9],counts[15],checksum);
    puts("BASELINE_VAD_DTX_OK");
    return 0;
}
