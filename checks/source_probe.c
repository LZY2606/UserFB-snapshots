#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "micromod-c/micromod.h"
int main(void) {
    signed char mod[1084+1024+8]={0};
    mod[43]=4; mod[45]=64; mod[49]=4; mod[950]=1;
    memcpy(mod+1080,"M.K.",4);
    mod[1084]=1; mod[1085]=(signed char)0xac; mod[1086]=0x10;
    for (int j=0;j<8;j++) mod[1084+1024+j]=(j&1)?60:-60;
    short a[800]={0}, b[800]={0};
    assert(micromod_initialise(mod,44100)==0);
    micromod_get_audio(a,400);
    assert(micromod_initialise(mod,44100)==0);
    micromod_get_audio(b,131); micromod_get_audio(b+262,269);
    assert(memcmp(a,b,sizeof a)==0);
    int found=0;
    for(int j=0;j<800;j++) if(a[j]) found=1;
    assert(found);
    puts("baseline ok");
}
