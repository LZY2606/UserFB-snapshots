/*
 * examples/seh_resume.c
 *
 * Small, self-contained demonstration of the selective Win32 SEH entry
 * emu_env_w32_seh_run(). All guest bytes are hand-assembled x86 and are
 * executed by libemu's own interpreter; this program only prepares the
 * CPU state, guest memory, the FS chain and a scratch region.
 *
 * It shows three things:
 *   1. ordinary arithmetic with no exception reaches stop_eip;
 *   2. a DIV zero-divide is dispatched to a handler that edits CONTEXT.EIP
 *      so execution resumes past the faulting instruction;
 *   3. a first handler returns ExceptionContinueSearch and a second one
 *      performs the resume, each receiving the original fault CONTEXT.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "emu/emu.h"
#include "emu/emu_cpu.h"
#include "emu/emu_memory.h"
#include "emu/environment/emu_env.h"
#include "emu/environment/win32/emu_env_w32_seh.h"

#define CODE_BASE    0x00010000u
#define SKIP_ADDR    (CODE_BASE + 0x20u)
#define STOP_ADDR    (CODE_BASE + 0x40u)
#define HANDLER_BASE 0x00400000u
#define REC_BASE     0x00300000u
#define STACK_TOP    0x00120000u
#define SCRATCH_BASE 0x00200000u
#define SCRATCH_SIZE 0x2000u
#define CTX_EIP_OFF  0xb8u

static void put32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v);
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static void set_fs_head(struct emu_memory *mem, uint32_t head)
{
	emu_memory_segment_select(mem, s_fs);
	assert(emu_memory_write_dword(mem, 0, head) == 0);
	emu_memory_segment_select(mem, s_cs);
}

static void write_record(struct emu_memory *mem, uint32_t addr, uint32_t next,
                         uint32_t handler)
{
	assert(emu_memory_write_dword(mem, addr, next) == 0);
	assert(emu_memory_write_dword(mem, addr + 4, handler) == 0);
}

/* mov dword [SCRATCH_BASE+80+0xb8], target ; xor eax,eax ; ret */
static size_t resume_handler(unsigned char *h, uint32_t target)
{
	size_t n = 0;
	h[n++] = 0xc7; h[n++] = 0x05;
	put32(h + n, SCRATCH_BASE + 80u + CTX_EIP_OFF); n += 4;
	put32(h + n, target); n += 4;
	h[n++] = 0x31; h[n++] = 0xc0;
	h[n++] = 0xc3;
	return n;
}

/* mov eax, disposition ; ret */
static size_t disposition_handler(unsigned char *h, uint32_t disposition)
{
	size_t n = 0;
	h[n++] = 0xb8; put32(h + n, disposition); n += 4;
	h[n++] = 0xc3;
	return n;
}

static struct emu_env_w32_seh_report *
run(struct emu_env *env, uint32_t max_steps, uint32_t max_handlers)
{
	struct emu_env_w32_seh_options opt;
	struct emu_env_w32_seh_report *report = NULL;
	memset(&opt, 0, sizeof opt);
	opt.scratch_base = SCRATCH_BASE;
	opt.scratch_size = SCRATCH_SIZE;
	opt.stop_eip = STOP_ADDR;
	opt.max_steps = max_steps;
	opt.max_handlers = max_handlers;
	assert(emu_env_w32_seh_run(env, &opt, &report) == 0);
	return report;
}

static const char *reason_name(int reason)
{
	switch (reason)
	{
	case EMU_W32_SEH_STOP_EIP:             return "STOP_EIP";
	case EMU_W32_SEH_UNHANDLED:            return "UNHANDLED";
	case EMU_W32_SEH_BAD_CHAIN:            return "BAD_CHAIN";
	case EMU_W32_SEH_HANDLER_FAULT:        return "HANDLER_FAULT";
	case EMU_W32_SEH_UNSUPPORTED:          return "UNSUPPORTED";
	case EMU_W32_SEH_BUDGET:               return "BUDGET";
	case EMU_W32_SEH_ILLEGAL_DISPOSITION:  return "ILLEGAL_DISPOSITION";
	default:                               return "BAD_ARGUMENT";
	}
}

static void map(struct emu_memory *mem)
{
	static const unsigned char zeros[256] = {0};
	assert(emu_memory_write_block(mem, CODE_BASE, zeros, 0x40) == 0);
	assert(emu_memory_write_block(mem, HANDLER_BASE, zeros, 0x40) == 0);
	assert(emu_memory_write_block(mem, REC_BASE, zeros, 0x20) == 0);
	assert(emu_memory_write_block(mem, SCRATCH_BASE, zeros, SCRATCH_SIZE) == 0);
}

static void demo_normal(struct emu *e, struct emu_env *env)
{
	struct emu_cpu *cpu = emu_cpu_get(e);
	struct emu_memory *mem = emu_memory_get(e);
	unsigned char code[0x40];
	size_t n = 0;

	map(mem);
	set_fs_head(mem, 0xffffffffu);
	memset(code, 0x90, sizeof code);
	code[n++] = 0xb8; put32(code + n, 7); n += 4;   /* mov eax, 7     */
	code[n++] = 0x83; code[n++] = 0xc0; code[n++] = 5; /* add eax, 5   */
	assert(emu_memory_write_block(mem, CODE_BASE, code, sizeof code) == 0);
	emu_cpu_reg32_set(cpu, esp, STACK_TOP);
	emu_cpu_eip_set(cpu, CODE_BASE);

	struct emu_env_w32_seh_report *r = run(env, 64, 4);
	printf("[normal]      reason=%s steps=%u eax=0x%x handlers=%u\n",
	       reason_name(r->reason), r->steps, r->regs[eax], r->handlers_entered);
	assert(r->reason == EMU_W32_SEH_STOP_EIP && r->regs[eax] == 12);
	emu_env_w32_seh_report_free(r);
}

static void demo_resume(struct emu *e, struct emu_env *env)
{
	struct emu_cpu *cpu = emu_cpu_get(e);
	struct emu_memory *mem = emu_memory_get(e);
	unsigned char code[0x40], handler[32];
	size_t n = 0, hn;

	map(mem);
	hn = resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(mem, HANDLER_BASE, handler, hn) == 0);
	write_record(mem, REC_BASE, 0xffffffffu, HANDLER_BASE);
	set_fs_head(mem, REC_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;             /* xor ecx, ecx */
	code[n++] = 0xf7; code[n++] = 0xf1;             /* div ecx      */
	code[SKIP_ADDR - CODE_BASE] = 0xb8;
	put32(code + (SKIP_ADDR - CODE_BASE) + 1, 42); /* mov eax, 42  */
	assert(emu_memory_write_block(mem, CODE_BASE, code, sizeof code) == 0);

	emu_cpu_reg32_set(cpu, esp, STACK_TOP);
	emu_cpu_eip_set(cpu, CODE_BASE);

	struct emu_env_w32_seh_report *r = run(env, 64, 4);
	printf("[resume]      reason=%s fault_eip=0x%x handlers=%u eax=0x%x\n",
	       reason_name(r->reason), r->fault_eip, r->handlers_entered, r->regs[eax]);
	assert(r->reason == EMU_W32_SEH_STOP_EIP);
	assert(r->fault_eip == CODE_BASE + 2);
	assert(r->handlers_entered == 1 && r->regs[eax] == 42);
	emu_env_w32_seh_report_free(r);
}

static void demo_search_then_resume(struct emu *e, struct emu_env *env)
{
	struct emu_cpu *cpu = emu_cpu_get(e);
	struct emu_memory *mem = emu_memory_get(e);
	unsigned char code[0x40], h1[16], h2[32];
	size_t n = 0, h1n, h2n;

	map(mem);
	h1n = disposition_handler(h1, 1);               /* ContinueSearch */
	h2n = resume_handler(h2, SKIP_ADDR);
	assert(emu_memory_write_block(mem, HANDLER_BASE, h1, h1n) == 0);
	assert(emu_memory_write_block(mem, HANDLER_BASE + 0x20, h2, h2n) == 0);

	write_record(mem, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(mem, REC_BASE + 8, 0xffffffffu, HANDLER_BASE + 0x20);
	set_fs_head(mem, REC_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf9;             /* idiv ecx */
	code[SKIP_ADDR - CODE_BASE] = 0xb8;
	put32(code + (SKIP_ADDR - CODE_BASE) + 1, 7);
	assert(emu_memory_write_block(mem, CODE_BASE, code, sizeof code) == 0);

	emu_cpu_reg32_set(cpu, esp, STACK_TOP);
	emu_cpu_eip_set(cpu, CODE_BASE);

	struct emu_env_w32_seh_report *r = run(env, 64, 4);
	printf("[search]      reason=%s handlers=%u eax=0x%x dispositions={%u,%u}\n",
	       reason_name(r->reason), r->handlers_entered, r->regs[eax],
	       r->attempts[0].disposition, r->attempts[1].disposition);
	assert(r->reason == EMU_W32_SEH_STOP_EIP);
	assert(r->handlers_entered == 2);
	assert(r->attempts[0].disposition == 1);
	assert(r->attempts[1].disposition == 0);
	assert(r->regs[eax] == 7);
	emu_env_w32_seh_report_free(r);
}

int main(void)
{
	struct emu *e = emu_new();
	assert(e);
	struct emu_env *env = emu_env_new(e);
	assert(env);

	demo_normal(e, env);
	demo_resume(e, env);
	demo_search_then_resume(e, env);

	emu_env_free(env);
	emu_free(e);
	puts("SEH_RESUME_COMPLETE");
	return 0;
}
