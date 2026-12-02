#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "emu/emu.h"
#include "emu/emu_cpu.h"
#include "emu/emu_memory.h"
#include "emu/environment/emu_env.h"
#include "emu/environment/win32/emu_env_w32.h"
int main(void) {
 struct emu *e=emu_new(); assert(e);
 struct emu_cpu *c=emu_cpu_get(e); struct emu_memory *m=emu_memory_get(e);
 const unsigned char normal[]={0xb8,7,0,0,0,0x83,0xc0,5};
 assert(emu_memory_write_block(m,0x1000,normal,sizeof normal)==0);
 emu_cpu_eip_set(c,0x1000);
 for(int i=0;i<2;i++){assert(emu_cpu_parse(c)==0);assert(emu_cpu_step(c)==0);}
 assert(emu_cpu_reg32_get(c,eax)==12); puts("NORMAL eax=12 instructions=2");
 struct emu_env *env=emu_env_new(e); assert(env);
 unsigned char stack[8192]={0}; assert(emu_memory_write_block(m,0x11e000,stack,sizeof stack)==0);
 const unsigned char divzero[]={0xf7,0xf1};
 assert(emu_memory_write_block(m,0x1000,divzero,2)==0);
 emu_cpu_reg32_set(c,eax,8);emu_cpu_reg32_set(c,edx,0);emu_cpu_reg32_set(c,ecx,0);
 emu_cpu_reg32_set(c,esp,0x11f000);emu_cpu_eip_set(c,0x1000);
 assert(emu_cpu_parse(c)==0);assert(emu_cpu_step(c)==-1);
 printf("DIVZERO step=-1 parsed_eip=%x\n",emu_cpu_eip_get(c));
 assert(emu_memory_write_dword(m,0x3000,0xffffffff)==0);
 assert(emu_memory_write_dword(m,0x3004,0x2000)==0);
 emu_memory_segment_select(m,s_fs);assert(emu_memory_write_dword(m,0,0x3000)==0);emu_memory_segment_select(m,s_cs);
 assert(emu_env_w32_step_failed(env)==0);
 assert(emu_cpu_eip_get(c)==0x2000);assert(emu_cpu_reg32_get(c,esp)==0x11eff8);
 puts("LEGACY_SEH handler=2000 esp=11eff8 no_context_dispatch");
 emu_env_free(env);emu_free(e); puts("BASELINE_COMPLETE");return 0;
}
