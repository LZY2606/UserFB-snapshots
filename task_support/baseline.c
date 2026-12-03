#include <assert.h>
#include <stdio.h>
#include "x86emu.h"
static x86emu_t *fresh(void) {
 x86emu_t *e=x86emu_new(X86EMU_PERM_RWX,0);assert(e);
 x86emu_set_seg_register(e,e->x86.R_CS_SEL,0);
 x86emu_set_seg_register(e,e->x86.R_DS_SEL,0);
 x86emu_set_seg_register(e,e->x86.R_ES_SEL,0);
 x86emu_set_seg_register(e,e->x86.R_SS_SEL,0);
 e->x86.R_EIP=0x1000;e->x86.R_SP=0x8000;e->max_instr=32;return e;
}
static void load(x86emu_t *e,unsigned at,const unsigned char *p,size_t n){for(size_t i=0;i<n;i++)x86emu_write_byte(e,at+i,p[i]);}
int main(void) {
 x86emu_t *e=fresh();const unsigned char p[]={0xf3,0xa4,0xf4};
 load(e,0x1000,p,sizeof p);e->x86.R_SI=0x2000;e->x86.R_DI=0x3000;e->x86.R_CX=4;
 for(unsigned i=0;i<4;i++)x86emu_write_byte(e,0x2000+i,0x41+i);
 unsigned rs=x86emu_run(e,X86EMU_RUN_MAX_INSTR);
 assert(rs==0);assert(e->x86.mode & _MODE_HALTED);assert(e->x86.R_CX==0);assert(e->x86.R_SI==0x2004);assert(e->x86.R_DI==0x3004);
 for(unsigned i=0;i<4;i++)assert(x86emu_read_byte(e,0x3000+i)==0x41+i);
 printf("BASE_REP bytes=4 cx=0 si=8196 di=12292\n");x86emu_done(e);
 e=fresh();const unsigned char q[]={0xcd,0x30,0xf4};const unsigned char h[]={0xb0,0x5a,0xcf};
 load(e,0x1000,q,sizeof q);load(e,0x4000,h,sizeof h);
 x86emu_write_word(e,0x30*4,0x4000);x86emu_write_word(e,0x30*4+2,0);
 rs=x86emu_run(e,X86EMU_RUN_MAX_INSTR);assert(rs==0);assert(e->x86.mode & _MODE_HALTED);
 assert(e->x86.R_AL==0x5a);assert(e->x86.R_SP==0x8000);assert(e->x86.intr_stats[0x30]==1);
 printf("BASE_IVT vector=48 al=90 sp=32768 deliveries=1\n");x86emu_done(e);return 0;
}
