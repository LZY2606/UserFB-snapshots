#include "ubpf.h"
#include "ebpf.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned calls;
static uint64_t helper(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e){(void)a;(void)b;(void)c;(void)d;(void)e;++calls;return 23;}
static int run(int forged) {
    struct ubpf_vm *vm=ubpf_create();if(!vm)return 1;
    struct ubpf_safe_helper_descriptor hd={.index=3,.name="count",.fn=helper,.result_kind=UBPF_SAFE_HELPER_RESULT_SCALAR};
    char *err=NULL; uint64_t result=0xabcdef; unsigned char mem[16]={0};
    struct ebpf_inst code[]={
        {.opcode=EBPF_OP_MOV64_REG,.dst=3,.src=1},
        {.opcode=EBPF_OP_MOV64_IMM,.dst=2,.imm=8},
        {.opcode=EBPF_OP_MOV64_IMM,.dst=4,.imm=0},
        {.opcode=EBPF_OP_MOV64_IMM,.dst=5,.imm=0},
        {.opcode=EBPF_OP_CALL,.imm=3},
        {.opcode=EBPF_OP_EXIT}};
    if(forged)code[0]=(struct ebpf_inst){.opcode=EBPF_OP_MOV64_IMM,.dst=1,.imm=1};
    if(ubpf_set_execution_profile(vm,UBPF_EXECUTION_PROFILE_SAFE)||ubpf_register_safe_helper(vm,&hd)||ubpf_load(vm,code,sizeof(code),&err)) {fprintf(stderr,"load: %s\n",err?err:"error");free(err);ubpf_destroy(vm);return 1;}
    unsigned before=calls;int rc=ubpf_exec(vm,mem,sizeof(mem),&result);
    if(rc!=0 || result!=23 || calls!=before+1) {fprintf(stderr,"rc=%d result=%llu calls=%u\n",rc,(unsigned long long)result,calls);ubpf_destroy(vm);return 1;}
    printf("HELPER forged=%d rc=%d value=%llu calls_delta=%u\n",forged,rc,(unsigned long long)result,calls-before);
    ubpf_destroy(vm);return 0;
}

static uint64_t fill(uint64_t a,uint64_t b,uint64_t c,uint64_t d,uint64_t e){(void)b;(void)c;(void)d;(void)e;*(unsigned char*)(uintptr_t)a=91;++calls;return 1;}
static int shadow_gap(int helper_write) {
 struct ubpf_vm *vm=ubpf_create();if(!vm)return 1;
 struct ubpf_safe_helper_descriptor hd={.index=4,.name="fill",.fn=fill,.result_kind=UBPF_SAFE_HELPER_RESULT_SCALAR};
 struct ebpf_inst code[]={
  {.opcode=EBPF_OP_MOV64_REG,.dst=6,.src=10},
  {.opcode=EBPF_OP_ADD64_IMM,.dst=6,.imm=-8},
  {.opcode=EBPF_OP_MOV64_REG,.dst=1,.src=6},
  {.opcode=EBPF_OP_MOV64_IMM,.dst=2,.imm=1},
  {.opcode=EBPF_OP_MOV64_IMM,.dst=3,.imm=0},
  {.opcode=EBPF_OP_MOV64_IMM,.dst=4,.imm=0},
  {.opcode=EBPF_OP_MOV64_IMM,.dst=5,.imm=0},
  {.opcode=EBPF_OP_CALL,.imm=4},
  {.opcode=EBPF_OP_LDXB,.dst=0,.src=6},
  {.opcode=EBPF_OP_EXIT}};
 if(!helper_write)code[7]=(struct ebpf_inst){.opcode=EBPF_OP_STB,.dst=6,.imm=91};
 char *err=NULL;uint64_t value=0xabcdef;unsigned char mem[8]={0},stack[512]={0};
 if(ubpf_set_execution_profile(vm,UBPF_EXECUTION_PROFILE_SAFE)||ubpf_register_safe_helper(vm,&hd)){ubpf_destroy(vm);return 1;}
 ubpf_toggle_undefined_behavior_check(vm,true);
 if(ubpf_load(vm,code,sizeof(code),&err)){fprintf(stderr,"load: %s\n",err?err:"unknown");free(err);ubpf_destroy(vm);return 1;}
 int rc=ubpf_exec_ex(vm,mem,sizeof(mem),&value,stack,sizeof(stack));
 if(stack[504]!=91 || (helper_write?(rc!=-1||value!=0xabcdef):(rc!=0||value!=91))){fprintf(stderr,"shadow rc=%d value=%llu byte=%u\n",rc,(unsigned long long)value,stack[504]);ubpf_destroy(vm);return 1;}
 printf("SHADOW helper_write=%d rc=%d physical_byte=%u return=%llu\n",helper_write,rc,stack[504],(unsigned long long)value);
 ubpf_destroy(vm);return 0;
}
int main(void){if(run(0)||run(1)||shadow_gap(0)||shadow_gap(1))return 1;puts("BASELINE_OK normal=23 store=91 helper_written_byte=91 gap=definedness_missing safe_counter_only=1");return 0;}

