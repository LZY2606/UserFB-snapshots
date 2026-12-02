#include <Zydis/Zydis.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do {if(!(x)){fprintf(stderr,"baseline failed line %d\n",__LINE__);return 1;}} while(0)
int main(void) {
 const ZyanU8 bytes[]={0x25,0xf8,0x0f,0,0,0x41,0x8b,0x0c,0x07,0x49,0x8d,0x04,0x06,0xff,0xe0};
 ZydisDecoder decoder;CHECK(ZYAN_SUCCESS(ZydisDecoderInit(&decoder,ZYDIS_MACHINE_MODE_LONG_64,ZYDIS_STACK_WIDTH_64)));
 ZyanUSize offset=0,count=0;
 while(offset<sizeof(bytes)) {
  ZydisDecodedInstruction full,split;
  ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT],op2[ZYDIS_MAX_OPERAND_COUNT];
  ZydisDecoderContext ctx;
  CHECK(ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder,bytes+offset,sizeof(bytes)-offset,&full,ops)));
  CHECK(ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&decoder,&ctx,bytes+offset,sizeof(bytes)-offset,&split)));
  CHECK(ZYAN_SUCCESS(ZydisDecoderDecodeOperands(&decoder,&ctx,&split,op2,split.operand_count)));
  CHECK(full.length==split.length && full.mnemonic==split.mnemonic);
  CHECK(full.operand_count==split.operand_count);
  for(ZyanU8 i=0;i<full.operand_count;++i)CHECK(ops[i].type==op2[i].type && ops[i].size==op2[i].size && ops[i].actions==op2[i].actions);
  if(count==0)CHECK(full.mnemonic==ZYDIS_MNEMONIC_AND && ops[0].reg.value==ZYDIS_REGISTER_EAX && ops[1].imm.value.u==0xff8);
  if(count==1)CHECK(full.mnemonic==ZYDIS_MNEMONIC_MOV && ops[1].mem.base==ZYDIS_REGISTER_R15 && ops[1].mem.index==ZYDIS_REGISTER_RAX && ops[1].size==32);
  if(count==2)CHECK(full.mnemonic==ZYDIS_MNEMONIC_LEA && ops[1].mem.base==ZYDIS_REGISTER_R14 && ops[1].mem.index==ZYDIS_REGISTER_RAX);
  if(count==3)CHECK(full.mnemonic==ZYDIS_MNEMONIC_JMP && ops[0].reg.value==ZYDIS_REGISTER_RAX);
  offset+=full.length;++count;
 }
 CHECK(count==4 && offset==sizeof(bytes));
 CHECK(ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64,ZYDIS_REGISTER_AH)==8);
 CHECK(ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64,ZYDIS_REGISTER_AH)==ZYDIS_REGISTER_RAX);
 puts("DECODE_OPERAND_BASELINE_OK instructions=4 bytes=15");
 puts("SPLIT_FULL_OPERANDS_AGREE");
 puts("REGISTER_ALIAS_BASELINE_OK AH=8 RAX=64");
 return 0;
}
