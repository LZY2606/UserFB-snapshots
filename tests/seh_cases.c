/*
 * Hand-assembled Win32 SEH cases for emu_env_w32_seh_run().
 *
 * Every guest byte is plain x86 machine code; there is no assembler.
 * The cases exercise selective divide-by-zero dispatch, FS chain walks
 * and the step/handler budgets, all driven through the real interpreter.
 */

#include <assert.h>
#include <string.h>

#include "task_support/check.h"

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
#define DATA_BASE    0x00500000u
#define MARKER_BASE  0x00600000u
#define BAD_ADDR     0x00f00000u  /* deliberately unmapped */

#define STACK_TOP    0x00120000u
#define SCRATCH_BASE 0x00200000u
#define SCRATCH_SIZE 0x2000u
#define EXC_ADDR     SCRATCH_BASE
#define CTX_ADDR     (SCRATCH_BASE + 80u)

#define CODE_CAP     (STOP_ADDR - CODE_BASE)

struct world
{
	struct emu *e;
	struct emu_env *env;
	struct emu_cpu *cpu;
	struct emu_memory *mem;
};

static void put32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v);
	p[1] = (unsigned char)(v >> 8);
	p[2] = (unsigned char)(v >> 16);
	p[3] = (unsigned char)(v >> 24);
}

static void world_begin(struct world *w)
{
	static const unsigned char zeros[256] = {0};

	memset(w, 0, sizeof *w);
	w->e = emu_new();
	assert(w->e);
	w->env = emu_env_new(w->e);
	assert(w->env);
	w->cpu = emu_cpu_get(w->e);
	w->mem = emu_memory_get(w->e);

	assert(emu_memory_write_block(w->mem, CODE_BASE, zeros, CODE_CAP) == 0);
	assert(emu_memory_write_block(w->mem, HANDLER_BASE, zeros, 256) == 0);
	assert(emu_memory_write_block(w->mem, REC_BASE, zeros, 64) == 0);
	assert(emu_memory_write_block(w->mem, DATA_BASE, zeros, 64) == 0);
	assert(emu_memory_write_block(w->mem, MARKER_BASE, zeros, 64) == 0);
	assert(emu_memory_write_block(w->mem, SCRATCH_BASE, zeros, SCRATCH_SIZE) == 0);
}

static void world_end(struct world *w)
{
	emu_env_free(w->env);
	emu_free(w->e);
}

static void set_fs_head(struct world *w, uint32_t head)
{
	emu_memory_segment_select(w->mem, s_fs);
	assert(emu_memory_write_dword(w->mem, 0, head) == 0);
	emu_memory_segment_select(w->mem, s_cs);
}

static void write_record(struct world *w, uint32_t addr, uint32_t next,
                         uint32_t handler)
{
	assert(emu_memory_write_dword(w->mem, addr, next) == 0);
	assert(emu_memory_write_dword(w->mem, addr + 4, handler) == 0);
}

/* Fill a code buffer with NOPs and publish it at CODE_BASE. */
static void load_code(struct world *w, const unsigned char *code, size_t len)
{
	unsigned char buf[CODE_CAP];
	assert(len <= CODE_CAP);
	memset(buf, 0x90, sizeof buf);
	memcpy(buf, code, len);
	assert(emu_memory_write_block(w->mem, CODE_BASE, buf, sizeof buf) == 0);
}

/*
 * Resuming handler:
 *   mov dword [CTX_ADDR + EIP], target
 *   xor eax, eax
 *   ret
 */
static size_t build_resume_handler(unsigned char *h, uint32_t target)
{
	size_t n = 0;
	h[n++] = 0xc7; h[n++] = 0x05;
	put32(h + n, CTX_ADDR + 0xb8); n += 4;      /* &CONTEXT.EIP */
	put32(h + n, target);           n += 4;      /* new EIP      */
	h[n++] = 0x31; h[n++] = 0xc0;               /* xor eax, eax */
	h[n++] = 0xc3;                              /* ret          */
	return n;
}

/* Handler returning a fixed disposition in EAX. */
static size_t build_disposition_handler(unsigned char *h, uint32_t disposition)
{
	size_t n = 0;
	h[n++] = 0xb8;
	put32(h + n, disposition); n += 4;          /* mov eax, disp */
	h[n++] = 0xc3;                              /* ret           */
	return n;
}

static int run_with(struct world *w, uint32_t start_eip, uint32_t stop_eip,
                    uint32_t max_steps, uint32_t max_handlers,
                    struct emu_env_w32_seh_report **out)
{
	struct emu_env_w32_seh_options opt;
	memset(&opt, 0, sizeof opt);
	opt.scratch_base = SCRATCH_BASE;
	opt.scratch_size = SCRATCH_SIZE;
	opt.stop_eip = stop_eip;
	opt.max_steps = max_steps;
	opt.max_handlers = max_handlers;

	emu_cpu_eip_set(w->cpu, start_eip);
	return emu_env_w32_seh_run(w->env, &opt, out);
}

static int run_default(struct world *w, struct emu_env_w32_seh_report **out,
                       uint32_t max_steps, uint32_t max_handlers)
{
	return run_with(w, CODE_BASE, STOP_ADDR, max_steps, max_handlers, out);
}

static void install_single_chain(struct world *w, uint32_t handler)
{
	write_record(w, REC_BASE, 0xffffffffu, handler);
	set_fs_head(w, REC_BASE);
}

/* ---- dispatch group --------------------------------------------------- */

static int case_resume_skips_divzero(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP];
	unsigned char handler[32];
	size_t hn, n = 0;

	world_begin(&w);
	hn = build_resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;             /* xor ecx, ecx */
	code[n++] = 0xf7; code[n++] = 0xf1;             /* div ecx      */
	code[SKIP_ADDR - CODE_BASE + 0] = 0xb8;         /* mov eax, 42  */
	put32(code + (SKIP_ADDR - CODE_BASE) + 1, 42);
	load_code(&w, code, sizeof code);

	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == CODE_BASE + 2);
	TASK_CHECK(r->handlers_entered == 1);
	TASK_CHECK(r->attempt_count == 1);
	TASK_CHECK(r->attempts[0].record == REC_BASE);
	TASK_CHECK(r->attempts[0].handler == HANDLER_BASE);
	TASK_CHECK(r->attempts[0].disposition == 0);
	TASK_CHECK(r->attempts[0].returned == 1);
	TASK_CHECK(r->regs[eax] == 42);
	TASK_CHECK(r->eip == STOP_ADDR);
	TASK_CHECK(r->steps > 0 && r->steps <= 64);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_search_then_resume(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP], h1[16], h2[32];
	size_t n = 0, h1n, h2n;

	world_begin(&w);

	h1n = build_disposition_handler(h1, 1);            /* ContinueSearch */
	h2n = build_resume_handler(h2, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h1, h1n) == 0);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE + 0x20, h2, h2n) == 0);

	write_record(&w, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(&w, REC_BASE + 8, 0xffffffffu, HANDLER_BASE + 0x20);
	set_fs_head(&w, REC_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf9;               /* idiv ecx */
	code[SKIP_ADDR - CODE_BASE + 0] = 0xb8;
	put32(code + (SKIP_ADDR - CODE_BASE) + 1, 7);
	load_code(&w, code, sizeof code);

	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->handlers_entered == 2);
	TASK_CHECK(r->attempts[0].record == REC_BASE);
	TASK_CHECK(r->attempts[0].handler == HANDLER_BASE);
	TASK_CHECK(r->attempts[0].disposition == 1);
	TASK_CHECK(r->attempts[1].record == REC_BASE + 8);
	TASK_CHECK(r->attempts[1].handler == HANDLER_BASE + 0x20);
	TASK_CHECK(r->attempts[1].disposition == 0);
	TASK_CHECK(r->regs[eax] == 7);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_search_discards_context_edits(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP], h1[32], h2[48];
	size_t n = 0, h1n = 0, h2n = 0;
	uint32_t marker;

	world_begin(&w);

	/* handler 1: corrupt CONTEXT.EAX, then ContinueSearch */
	h1[h1n++] = 0xc7; h1[h1n++] = 0x05;
	put32(h1 + h1n, CTX_ADDR + 0xb0); h1n += 4;
	put32(h1 + h1n, 0xaaaaaaaau);     h1n += 4;
	h1n += build_disposition_handler(h1 + h1n, 1);

	/* handler 2: publish the CONTEXT.EAX it received, then resume */
	h2[h2n++] = 0x8b; h2[h2n++] = 0x05;                    /* mov eax,[CTX.EAX] */
	put32(h2 + h2n, CTX_ADDR + 0xb0); h2n += 4;
	h2[h2n++] = 0x89; h2[h2n++] = 0x05;                    /* mov [MARKER],eax */
	put32(h2 + h2n, MARKER_BASE); h2n += 4;
	h2[h2n++] = 0xc7; h2[h2n++] = 0x05;
	put32(h2 + h2n, CTX_ADDR + 0xb8); h2n += 4;
	put32(h2 + h2n, SKIP_ADDR);       h2n += 4;
	h2[h2n++] = 0x31; h2[h2n++] = 0xc0;
	h2[h2n++] = 0xc3;

	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h1, h1n) == 0);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE + 0x30, h2, h2n) == 0);

	write_record(&w, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(&w, REC_BASE + 8, 0xffffffffu, HANDLER_BASE + 0x30);
	set_fs_head(&w, REC_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf1;
	load_code(&w, code, sizeof code);

	emu_cpu_reg32_set(w.cpu, eax, 0x11223344u);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->handlers_entered == 2);
	TASK_CHECK(emu_memory_read_dword(w.mem, MARKER_BASE, &marker) == 0);
	TASK_CHECK(marker == 0x11223344u);       /* handler 1's edit was dropped */
	TASK_CHECK(r->regs[eax] == 0x11223344u); /* resumed from original context */
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_ret16_form(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP], h[32];
	size_t n = 0, hn = 0;

	world_begin(&w);
	h[hn++] = 0xc7; h[hn++] = 0x05;
	put32(h + hn, CTX_ADDR + 0xb8); hn += 4;
	put32(h + hn, SKIP_ADDR);       hn += 4;
	h[hn++] = 0x31; h[hn++] = 0xc0;
	h[hn++] = 0xc2; h[hn++] = 0x10; h[hn++] = 0x00;   /* ret 16 */
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf1;
	load_code(&w, code, sizeof code);

	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->attempts[0].returned == 1);
	TASK_CHECK(r->attempts[0].disposition == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_exception_and_context_layout(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[16], h[64];
	size_t n = 0, hn = 0;
	uint32_t v;

	world_begin(&w);

	/* Publish the frame arguments, then ContinueSearch -> chain end. */
	h[hn++] = 0x8b; h[hn++] = 0x44; h[hn++] = 0x24; h[hn++] = 0x04;
	h[hn++] = 0x89; h[hn++] = 0x05;
	put32(h + hn, 0); hn += 4;
	put32(h + hn - 4, MARKER_BASE);                    /* [MARKER+0] = ExcRec */
	h[hn++] = 0x8b; h[hn++] = 0x44; h[hn++] = 0x24; h[hn++] = 0x08;
	h[hn++] = 0x89; h[hn++] = 0x05;
	put32(h + hn, 0); hn += 4;
	put32(h + hn - 4, MARKER_BASE + 4);                /* EstablisherFrame */
	h[hn++] = 0x8b; h[hn++] = 0x44; h[hn++] = 0x24; h[hn++] = 0x10;
	h[hn++] = 0x89; h[hn++] = 0x05;
	put32(h + hn, 0); hn += 4;
	put32(h + hn - 4, MARKER_BASE + 8);                /* DispatcherContext */
	hn += build_disposition_handler(h + hn, 1);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);

	write_record(&w, REC_BASE, 0xffffffffu, HANDLER_BASE);
	set_fs_head(&w, REC_BASE);

	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf1;
	load_code(&w, code, n);

	emu_cpu_reg32_set(w.cpu, eax, 0x55667788u);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNHANDLED);
	TASK_CHECK(r->fault_eip == CODE_BASE + 2);
	TASK_CHECK(r->handlers_entered == 1);

	/* EXCEPTION_RECORD: 80-byte x86 layout */
	TASK_CHECK(emu_memory_read_dword(w.mem, EXC_ADDR + 0x00, &v) == 0);
	TASK_CHECK(v == 0xc0000094u);
	TASK_CHECK(emu_memory_read_dword(w.mem, EXC_ADDR + 0x04, &v) == 0);
	TASK_CHECK(v == 0);                                /* Flags */
	TASK_CHECK(emu_memory_read_dword(w.mem, EXC_ADDR + 0x08, &v) == 0);
	TASK_CHECK(v == 0);                                /* nested record */
	TASK_CHECK(emu_memory_read_dword(w.mem, EXC_ADDR + 0x0c, &v) == 0);
	TASK_CHECK(v == CODE_BASE + 2);                    /* ExceptionAddress */
	TASK_CHECK(emu_memory_read_dword(w.mem, EXC_ADDR + 0x10, &v) == 0);
	TASK_CHECK(v == 0);                                /* NumberParameters */

	/* CONTEXT: 716-byte x86 layout */
	TASK_CHECK(emu_memory_read_dword(w.mem, CTX_ADDR + 0x00, &v) == 0);
	TASK_CHECK(v == 0x10007u);                         /* ContextFlags */
	TASK_CHECK(emu_memory_read_dword(w.mem, CTX_ADDR + 0x9c, &v) == 0);
	TASK_CHECK(v == 0);                                /* EDI unsupported/zero */
	TASK_CHECK(emu_memory_read_dword(w.mem, CTX_ADDR + 0xb0, &v) == 0);
	TASK_CHECK(v == 0x55667788u);                      /* EAX */
	TASK_CHECK(emu_memory_read_dword(w.mem, CTX_ADDR + 0xb8, &v) == 0);
	TASK_CHECK(v == CODE_BASE + 2);                    /* EIP */
	TASK_CHECK(emu_memory_read_dword(w.mem, CTX_ADDR + 0xc4, &v) == 0);
	TASK_CHECK(v == STACK_TOP);                        /* ESP */

	/* handler frame: return addr, ExcRec, EstablisherFrame, Ctx, DispCtx */
	TASK_CHECK(emu_memory_read_dword(w.mem, MARKER_BASE + 0, &v) == 0);
	TASK_CHECK(v == EXC_ADDR);
	TASK_CHECK(emu_memory_read_dword(w.mem, MARKER_BASE + 4, &v) == 0);
	TASK_CHECK(v == REC_BASE);
	TASK_CHECK(emu_memory_read_dword(w.mem, MARKER_BASE + 8, &v) == 0);
	TASK_CHECK(v == 0);

	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

/* Run a snippet that must zero-divide at CODE_BASE and get resumed. */
static int expect_resume(const unsigned char *code, size_t len)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char handler[32];
	size_t hn;

	world_begin(&w);
	hn = build_resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);
	load_code(&w, code, len);
	emu_cpu_reg32_set(w.cpu, eax, 8);
	emu_cpu_reg32_set(w.cpu, edx, 0);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == CODE_BASE + 2);
	TASK_CHECK(r->handlers_entered == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_div_widths_register(void)
{
	unsigned char code[16];
	size_t n;

	/* 8-bit register: xor ecx,ecx ; div cl (F6 /6) */
	n = 0;
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf6; code[n++] = 0xf1;
	TASK_CHECK(expect_resume(code, n) == 0);

	/* 16-bit register: 66 F7 /6 (div cx) */
	n = 0;
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0x66; code[n++] = 0xf7; code[n++] = 0xf1;
	TASK_CHECK(expect_resume(code, n) == 0);

	/* 32-bit register: idiv ecx (F7 /7) */
	n = 0;
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf9;
	TASK_CHECK(expect_resume(code, n) == 0);
	return 0;
}

static int case_div_widths_memory(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[16], handler[32];
	size_t n, hn;

	world_begin(&w);
	hn = build_resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);
	assert(emu_memory_write_dword(w.mem, DATA_BASE, 0) == 0);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	/* 8-bit memory: F6 /6 [DATA] */
	n = 0;
	code[n++] = 0xf6; code[n++] = 0x35; put32(code + n, 0); n += 4;
	put32(code + 2, DATA_BASE);
	load_code(&w, code, n);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == CODE_BASE);
	emu_env_w32_seh_report_free(r);

	/* 16-bit memory: 66 F7 /7 [DATA] (idiv r/m16) */
	r = NULL;
	n = 0;
	code[n++] = 0x66; code[n++] = 0xf7; code[n++] = 0x3d;
	put32(code + n, 0); n += 4;
	put32(code + 3, DATA_BASE);
	load_code(&w, code, n);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == CODE_BASE);
	emu_env_w32_seh_report_free(r);

	/* 32-bit memory: F7 /6 [DATA] (div r/m32) */
	r = NULL;
	n = 0;
	code[n++] = 0xf7; code[n++] = 0x35; put32(code + n, 0); n += 4;
	put32(code + 2, DATA_BASE);
	load_code(&w, code, n);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == CODE_BASE);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_normal_arithmetic_control(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[16];
	size_t n = 0;
	const uint32_t stop = CODE_BASE + 8;

	world_begin(&w);
	set_fs_head(&w, 0xffffffffu);

	code[n++] = 0xb8; put32(code + n, 0); n += 4;        /* mov eax, 7 */
	put32(code + 1, 7);
	code[n++] = 0x83; code[n++] = 0xc0; code[n++] = 5; /* add eax, 5 */
	load_code(&w, code, n);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_with(&w, CODE_BASE, stop, 64, 4, &r) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->fault_eip == 0);
	TASK_CHECK(r->handlers_entered == 0);
	TASK_CHECK(r->attempt_count == 0);
	TASK_CHECK(r->regs[eax] == 12);
	TASK_CHECK(r->steps == 2);	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_quotient_overflow_not_dispatched(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[32];
	size_t n;

	/* 8-bit overflow: AX=0xffff, divisor 1 -> 65535 does not fit AL */
	world_begin(&w);
	install_single_chain(&w, HANDLER_BASE);
	n = 0;
	code[n++] = 0xb8; put32(code + n, 0); n += 4;
	put32(code + 1, 0xffffu);
	code[n++] = 0xb1; code[n++] = 0x01;                 /* mov cl, 1 */
	code[n++] = 0xf6; code[n++] = 0xf1;                 /* div cl */
	load_code(&w, code, n);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNSUPPORTED);
	TASK_CHECK(r->fault_eip == 0);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);

	/* 32-bit overflow: EDX:EAX = 1:ffffffff, divisor 1 */
	world_begin(&w);
	install_single_chain(&w, HANDLER_BASE);
	n = 0;
	code[n++] = 0xba; put32(code + n, 0); n += 4;
	put32(code + 1, 1u);                                /* mov edx, 1 */
	code[n++] = 0xb8; put32(code + n, 0); n += 4;
	put32(code + 5, 0xffffffffu);
	code[n++] = 0xb9; put32(code + n, 0); n += 4;
	put32(code + 9, 1u);
	code[n++] = 0xf7; code[n++] = 0xf1;                 /* div ecx */
	load_code(&w, code, n);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	r = NULL;
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNSUPPORTED);
	TASK_CHECK(r->fault_eip == 0);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_unknown_and_access_failures(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[16];

	/* unknown opcode (hlt) must not be called a divide-by-zero */
	world_begin(&w);
	install_single_chain(&w, HANDLER_BASE);
	code[0] = 0xf4;
	load_code(&w, code, 1);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNSUPPORTED);
	TASK_CHECK(r->fault_eip == 0);
	TASK_CHECK(r->handlers_entered == 0);
	TASK_CHECK(r->steps == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);

	/* DIV through an unmapped operand fails the memory read */
	world_begin(&w);
	install_single_chain(&w, HANDLER_BASE);
	code[0] = 0xf7; code[1] = 0x35;
	put32(code + 2, BAD_ADDR);
	load_code(&w, code, 6);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	r = NULL;
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNSUPPORTED);
	TASK_CHECK(r->fault_eip == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

/* ---- chain group ------------------------------------------------------ */

static int case_chain_end_unhandled(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};

	world_begin(&w);
	set_fs_head(&w, 0xffffffffu);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNHANDLED);
	TASK_CHECK(r->handlers_entered == 0);
	TASK_CHECK(r->fault_eip == CODE_BASE + 2);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_default_handler_unhandled(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};

	world_begin(&w);
	write_record(&w, REC_BASE, 0xffffffffu, 0x7c800abcu);
	set_fs_head(&w, REC_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_UNHANDLED);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_self_cycle_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[16];
	size_t hn;

	world_begin(&w);
	hn = build_disposition_handler(h, 1);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	write_record(&w, REC_BASE, REC_BASE, HANDLER_BASE);   /* Next = self */
	set_fs_head(&w, REC_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 8) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	TASK_CHECK(r->handlers_entered == 1);
	TASK_CHECK(r->attempts[0].disposition == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_two_node_cycle_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[16];
	size_t hn;

	world_begin(&w);
	hn = build_disposition_handler(h, 1);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE + 0x10, h, hn) == 0);
	write_record(&w, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(&w, REC_BASE + 8, REC_BASE, HANDLER_BASE + 0x10);
	set_fs_head(&w, REC_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 8) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	TASK_CHECK(r->handlers_entered == 2);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_unreadable_head_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};

	world_begin(&w);
	set_fs_head(&w, BAD_ADDR);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_unreadable_next_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[16];
	size_t hn;

	world_begin(&w);
	hn = build_disposition_handler(h, 1);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	write_record(&w, REC_BASE, BAD_ADDR, HANDLER_BASE);
	set_fs_head(&w, REC_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 8) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	TASK_CHECK(r->handlers_entered == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_unaligned_record_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};

	world_begin(&w);
	set_fs_head(&w, REC_BASE + 1);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_wrapping_record_bad_chain(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};

	/* 0xfffffffc is dword aligned but record+7 wraps past 0xffffffff */
	world_begin(&w);
	set_fs_head(&w, 0xfffffffc);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);
	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BAD_CHAIN);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_next_sampled_before_handler_runs(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP], h1[32], h2[32];
	size_t n = 0, h1n = 0, h2n;

	world_begin(&w);

	/* handler 1 rewrites its own Next back to itself, then ContinueSearch */
	h1[h1n++] = 0xc7; h1[h1n++] = 0x05;
	put32(h1 + h1n, REC_BASE); h1n += 4;
	put32(h1 + h1n, REC_BASE); h1n += 4;
	h1n += build_disposition_handler(h1 + h1n, 1);

	h2n = build_resume_handler(h2, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h1, h1n) == 0);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE + 0x20, h2, h2n) == 0);

	write_record(&w, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(&w, REC_BASE + 8, 0xffffffffu, HANDLER_BASE + 0x20);
	set_fs_head(&w, REC_BASE);

	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf1;
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 8) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->handlers_entered == 2);   /* followed sampled Next, not self */
	TASK_CHECK(r->attempts[0].next == REC_BASE + 8);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

/* ---- limits group ----------------------------------------------------- */

static int case_step_budget_exact_boundary(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[16], handler[32];
	size_t n = 0, hn;
	const uint32_t resume_at = CODE_BASE + 4;
	const uint32_t stop_at = CODE_BASE + 9;

	world_begin(&w);
	hn = build_resume_handler(handler, resume_at);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);

	code[n++] = 0x31; code[n++] = 0xc9;             /* xor ecx, ecx */
	code[n++] = 0xf7; code[n++] = 0xf1;             /* div ecx      */
	code[n++] = 0xb8; put32(code + n, 0); n += 4;      /* mov eax, 42  */
	put32(code + 5, 42);
	load_code(&w, code, n);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	/* exactly six decode attempts: xor, div(fault), ctx-write, xor, ret, mov */
	TASK_CHECK(run_with(&w, CODE_BASE, stop_at, 6, 4, &r) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->steps == 6);
	TASK_CHECK(r->regs[eax] == 42);
	emu_env_w32_seh_report_free(r);

	/* one less must terminate as BUDGET, never as a handled success */
	r = NULL;
	TASK_CHECK(run_with(&w, CODE_BASE, stop_at, 5, 4, &r) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BUDGET);
	TASK_CHECK(r->steps == 5);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_handler_budget_zero(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char handler[32];
	size_t hn;

	world_begin(&w);
	hn = build_resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 0) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BUDGET);
	TASK_CHECK(r->handlers_entered == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_handler_budget_one_of_two(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[16];
	size_t hn;

	world_begin(&w);
	hn = build_disposition_handler(h, 1);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE + 0x10, h, hn) == 0);
	write_record(&w, REC_BASE, REC_BASE + 8, HANDLER_BASE);
	write_record(&w, REC_BASE + 8, 0xffffffffu, HANDLER_BASE + 0x10);
	set_fs_head(&w, REC_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 1) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_BUDGET);
	TASK_CHECK(r->handlers_entered == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_handler_secondary_fault(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[4] = {0x31, 0xc9, 0xf7, 0xf9};  /* idiv ecx again */

	world_begin(&w);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, sizeof h) == 0);
	install_single_chain(&w, HANDLER_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_HANDLER_FAULT);
	TASK_CHECK(r->handlers_entered == 1);
	TASK_CHECK(r->fault_eip == CODE_BASE + 2);   /* original fault, not handler's */
	TASK_CHECK(r->attempts[0].returned == 0);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_illegal_disposition(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[4] = {0x31, 0xc9, 0xf7, 0xf1};
	unsigned char h[16];
	size_t hn;

	world_begin(&w);
	hn = build_disposition_handler(h, 2);               /* bogus disposition */
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, h, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_ILLEGAL_DISPOSITION);
	TASK_CHECK(r->attempts[0].disposition == 2);
	TASK_CHECK(r->attempts[0].returned == 1);
	emu_env_w32_seh_report_free(r);
	world_end(&w);
	return 0;
}

static int case_report_survives_env_free(void)
{
	struct world w;
	struct emu_env_w32_seh_report *r = NULL;
	unsigned char code[CODE_CAP], handler[32];
	size_t n = 0, hn;
	uint32_t saved_handler, saved_record, saved_reason, saved_fault;

	world_begin(&w);
	hn = build_resume_handler(handler, SKIP_ADDR);
	assert(emu_memory_write_block(w.mem, HANDLER_BASE, handler, hn) == 0);
	install_single_chain(&w, HANDLER_BASE);
	memset(code, 0x90, sizeof code);
	code[n++] = 0x31; code[n++] = 0xc9;
	code[n++] = 0xf7; code[n++] = 0xf1;
	load_code(&w, code, sizeof code);
	emu_cpu_reg32_set(w.cpu, esp, STACK_TOP);

	TASK_CHECK(run_default(&w, &r, 64, 4) == 0);
	TASK_CHECK(r->reason == EMU_W32_SEH_STOP_EIP);
	TASK_CHECK(r->attempt_count == 1);
	saved_handler = r->attempts[0].handler;
	saved_record = r->attempts[0].record;
	saved_reason = (uint32_t)r->reason;
	saved_fault = r->fault_eip;

	emu_env_free(w.env);
	emu_free(w.e);

	/* the report owns its storage and stays readable without the env */
	TASK_CHECK(r->reason == (int)saved_reason);
	TASK_CHECK(r->fault_eip == saved_fault);
	TASK_CHECK(saved_handler == HANDLER_BASE);
	TASK_CHECK(saved_record == REC_BASE);
	TASK_CHECK(r->attempts[0].handler == HANDLER_BASE);
	TASK_CHECK(r->regs[esp] == STACK_TOP);
	emu_env_w32_seh_report_free(r);
	emu_env_w32_seh_report_free(NULL);                 /* must accept NULL */
	return 0;
}

const struct task_case task_cases[] = {
	/* dispatch */
	{ "dispatch", "resume_skips_divzero",        case_resume_skips_divzero },
	{ "dispatch", "search_then_resume",          case_search_then_resume },
	{ "dispatch", "search_discards_context",     case_search_discards_context_edits },
	{ "dispatch", "ret16_form",                  case_ret16_form },
	{ "dispatch", "exception_context_layout",    case_exception_and_context_layout },
	{ "dispatch", "div_widths_register",         case_div_widths_register },
	{ "dispatch", "div_widths_memory",           case_div_widths_memory },
	{ "dispatch", "normal_arithmetic",           case_normal_arithmetic_control },
	{ "dispatch", "overflow_not_dispatched",     case_quotient_overflow_not_dispatched },
	{ "dispatch", "unknown_and_access_failures", case_unknown_and_access_failures },
	/* chain */
	{ "chain", "chain_end_unhandled",          case_chain_end_unhandled },
	{ "chain", "default_handler_unhandled",    case_default_handler_unhandled },
	{ "chain", "self_cycle_bad_chain",         case_self_cycle_bad_chain },
	{ "chain", "two_node_cycle_bad_chain",     case_two_node_cycle_bad_chain },
	{ "chain", "unreadable_head_bad_chain",    case_unreadable_head_bad_chain },
	{ "chain", "unreadable_next_bad_chain",    case_unreadable_next_bad_chain },
	{ "chain", "unaligned_record_bad_chain",   case_unaligned_record_bad_chain },
	{ "chain", "wrapping_record_bad_chain",    case_wrapping_record_bad_chain },
	{ "chain", "next_sampled_before_handler",  case_next_sampled_before_handler_runs },
	/* limits */
	{ "limits", "step_budget_boundary",        case_step_budget_exact_boundary },
	{ "limits", "handler_budget_zero",         case_handler_budget_zero },
	{ "limits", "handler_budget_one_of_two",   case_handler_budget_one_of_two },
	{ "limits", "handler_secondary_fault",     case_handler_secondary_fault },
	{ "limits", "illegal_disposition",         case_illegal_disposition },
	{ "limits", "report_survives_env_free",    case_report_survives_env_free },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
