#include "bdshemu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int run(unsigned long long input, unsigned long long expect, unsigned char expected_immediate, int expected_write) {
    /* test eax,eax; jz clean; mov byte [rip+1],42; mov eax,7; ud2 */
    unsigned char code[]={0x85,0xc0,0x74,0x07,0xc6,0x05,0x01,0,0,0,0x2a,0xb8,0x07,0,0,0,0x0f,0x0b};
    unsigned char stack[8192]={0}, internal[sizeof(code)+sizeof(stack)]={0};
    SHEMU_CONTEXT ctx={0};
    ctx.ArchType=SHEMU_ARCH_TYPE_X86;ctx.Arch.X86.Mode=ND_CODE_64;
    ctx.Arch.X86.Ring=3;ctx.Shellcode=code;ctx.Stack=stack;ctx.Intbuf=internal;
    ctx.ShellcodeBase=0x100000;ctx.StackBase=0x200000;
    ctx.ShellcodeSize=sizeof(code);ctx.StackSize=sizeof(stack);ctx.IntbufSize=sizeof(internal);
    ctx.Arch.X86.Registers.RegRip=ctx.ShellcodeBase;ctx.Arch.X86.Registers.RegRsp=ctx.StackBase+4096;
    ctx.Arch.X86.Registers.RegRax=input;ctx.MaxInstructionsCount=64;
    SHEMU_STATUS status=ShemuEmulate(&ctx);
    int wrote=!!(ctx.Flags&SHEMU_FLAG_WRITE_SELF);
    if(status!=SHEMU_ABORT_CANT_EMULATE || ctx.Arch.X86.Registers.RegRax!=expect || code[12]!=expected_immediate || wrote!=expected_write) {
        fprintf(stderr,"status=%u rax=%llu immediate=%u self=%d\n",status,(unsigned long long)ctx.Arch.X86.Registers.RegRax,code[12],wrote);return 1;
    }
    printf("CONCRETE input=%llu rax=%llu immediate=%u self=%d status=%u\n",input,expect,code[12],wrote,status);return 0;
}
int main(void) {
    if(run(0,7,7,0)||run(1,42,42,1))return 1;
    puts("BASELINE_OK concrete_paths=2 normal_values=checked");return 0;
}
