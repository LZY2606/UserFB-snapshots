#ifndef CLIP_FIXTURE_H
#define CLIP_FIXTURE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void fixture_u16(unsigned char *p, unsigned v) {p[0]=v; p[1]=v>>8;}
static void fixture_u32(unsigned char *p, unsigned v) {fixture_u16(p,v); fixture_u16(p+2,v>>16);}
static unsigned fixture_note(unsigned char *p,unsigned ch,unsigned note) {
    p[0]=(unsigned char)(0x81+ch);p[1]=3;p[2]=(unsigned char)note;p[3]=1;return 4;
}
/* A legal uncompressed sample-mode IT, two patterns with 8 and 4 rows.
   Byte offsets intentionally leave zero-filled gaps between components. */
static int fixture_it(const char *path) {
    unsigned char b[832]={0}; unsigned p; FILE *out; unsigned row;
    memcpy(b,"IMPM",4);memcpy(b+4,"two independent music lanes",26);
    fixture_u16(b+32,3);fixture_u16(b+36,1);fixture_u16(b+38,2);
    fixture_u16(b+40,0x214);fixture_u16(b+42,0x214);fixture_u16(b+44,1);
    b[48]=128;b[49]=48;b[50]=6;b[51]=125;b[52]=128;
    memset(b+64,32,64);b[64]=12;b[65]=52;memset(b+128,64,64);
    b[192]=0;b[193]=1;b[194]=255;
    fixture_u32(b+195,256);fixture_u32(b+199,336);fixture_u32(b+203,512);
    memcpy(b+256,"IMPS",4);b[273]=64;b[274]=17;b[275]=64;
    memcpy(b+276,"looping triangle",16);b[302]=1;
    fixture_u32(b+304,64);fixture_u32(b+308,0);fixture_u32(b+312,64);
    fixture_u32(b+316,8363);fixture_u32(b+328,768);
    p=344;
    for(row=0;row<8;row++) {
        if(row==0){p+=fixture_note(b+p,0,60);p+=fixture_note(b+p,1,67);}
        if(row==2)p+=fixture_note(b+p,0,64);
        if(row==4)p+=fixture_note(b+p,1,72);
        b[p++]=0;
    }
    fixture_u16(b+336,p-344);fixture_u16(b+338,8);
    p=520;
    for(row=0;row<4;row++) {
        if(row==0){p+=fixture_note(b+p,0,72);p+=fixture_note(b+p,1,55);}
        if(row==2)p+=fixture_note(b+p,0,76);
        b[p++]=0;
    }
    fixture_u16(b+512,p-520);fixture_u16(b+514,4);
    for(row=0;row<64;row++){int v=row<32?(int)row*6-96:288-(int)row*6;b[768+row]=(unsigned char)(signed char)v;}
    out=fopen(path,"wb");if(!out)return -1;
    if(fwrite(b,1,sizeof b,out)!=sizeof b){fclose(out);return -1;}
    return fclose(out);
}
#endif
