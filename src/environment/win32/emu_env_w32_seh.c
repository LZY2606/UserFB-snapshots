/********************************************************************************
 *                               libemu
 *
 *                    - x86 shellcode emulation -
 *
 *
 * Copyright (C) 2007  Paul Baecher & Markus Koetter
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 *******************************************************************************/

/*
 * Selective Win32 SEH dispatch.
 *
 * Guest bytes are always executed by the existing emu_cpu_parse() /
 * emu_cpu_step() interpreter. This file only drives that interpreter,
 * recognises integer divide-by-zero faults and walks the FS:[0]
 * registration chain exactly like RtlDispatchException would, while
 * keeping every emulation artefact inside the caller-provided scratch
 * region.
 */

#include <stdlib.h>
#include <string.h>

#include "emu/emu.h"
#include "emu/emu_cpu.h"
#include "emu/emu_cpu_data.h"
#include "emu/emu_memory.h"
#include "emu/environment/emu_env.h"
#include "emu/environment/win32/emu_env_w32.h"
#include "emu/environment/win32/emu_env_w32_seh.h"

#define W32_SEH_DEFAULT_HANDLER   0x7c800abcu
#define W32_SEH_CHAIN_END         0xffffffffu

/* x86 EXCEPTION_RECORD layout, 80 bytes. */
#define EXC_RECORD_SIZE           80u
#define EXC_OFF_CODE              0x00u
#define EXC_OFF_FLAGS             0x04u
#define EXC_OFF_NEXTRECORD        0x08u
#define EXC_OFF_ADDRESS           0x0cu
#define EXC_OFF_NUMPARAMS         0x10u

/* x86 CONTEXT layout, 716 bytes. */
#define CONTEXT_SIZE              716u
#define CONTEXT_OFF_FLAGS         0x00u
#define CONTEXT_OFF_EDI           0x9cu
#define CONTEXT_OFF_ESI           0xa0u
#define CONTEXT_OFF_EBX           0xa4u
#define CONTEXT_OFF_EDX           0xa8u
#define CONTEXT_OFF_ECX           0xacu
#define CONTEXT_OFF_EAX           0xb0u
#define CONTEXT_OFF_EBP           0xb4u
#define CONTEXT_OFF_EIP           0xb8u
#define CONTEXT_OFF_EFLAGS        0xc0u
#define CONTEXT_OFF_ESP           0xc4u
#define CONTEXT_FULL_FLAGS        0x10007u

/* Handler frame: return address + four DWORD arguments. */
#define SEH_FRAME_SIZE            (5u * 4u)

struct seh_snapshot
{
	uint32_t regs[8];
	uint32_t eip;
	uint32_t eflags;
};

struct seh_run
{
	struct emu *emu;
	struct emu_cpu *cpu;
	struct emu_memory *mem;
	const struct emu_env_w32_seh_options *opt;

	struct emu_env_w32_seh_report *report;

	uint32_t retaddr;
	uint32_t exc_record_addr;
	uint32_t context_addr;

	struct seh_snapshot fault;
	int fault_recorded;

	/* total decode attempts, including failures */
	uint32_t steps;
	/* non-zero while executing inside a handler */
	int in_handler;
	/* Next record to search after the handler currently executing */
	uint32_t cursor;

	/* Registration records already entered in the current dispatch walk. */
	uint32_t *seen;
	uint32_t seen_count;
	uint32_t seen_cap;
};

void emu_env_w32_seh_report_free(struct emu_env_w32_seh_report *report)
{
	if (report == NULL)
		return;
	free(report->attempts);
	free(report);
}

static int report_set_reason(struct seh_run *run, int reason)
{
	run->report->reason = reason;
	return reason;
}

static int attempt_add(struct seh_run *run, uint32_t record, uint32_t handler,
                       uint32_t next)
{
	struct emu_env_w32_seh_attempt *grown;
	uint32_t n = run->report->attempt_count;

	grown = realloc(run->report->attempts,
	                (n + 1) * sizeof(struct emu_env_w32_seh_attempt));
	if (grown == NULL)
		return -1;
	run->report->attempts = grown;
	grown[n].record = record;
	grown[n].handler = handler;
	grown[n].next = next;
	grown[n].disposition = 0;
	grown[n].returned = 0;
	run->report->attempt_count = n + 1;
	return 0;
}

static void snapshot_take(struct seh_run *run, struct seh_snapshot *snap)
{
	int r;
	for (r = 0; r < 8; r++)
		snap->regs[r] = emu_cpu_reg32_get(run->cpu, r);
	snap->eip = emu_cpu_eip_get(run->cpu);
	snap->eflags = emu_cpu_eflags_get(run->cpu);
}

static void build_exception_record(struct seh_run *run, uint32_t fault_eip)
{
	uint8_t buf[EXC_RECORD_SIZE];

	memset(buf, 0, sizeof buf);
	/* ExceptionCode */
	buf[EXC_OFF_CODE + 0] = (uint8_t)(EMU_W32_SEH_EXCEPTION_INT_DIVIDE_BY_ZERO);
	buf[EXC_OFF_CODE + 1] = (uint8_t)(EMU_W32_SEH_EXCEPTION_INT_DIVIDE_BY_ZERO >> 8);
	buf[EXC_OFF_CODE + 2] = (uint8_t)(EMU_W32_SEH_EXCEPTION_INT_DIVIDE_BY_ZERO >> 16);
	buf[EXC_OFF_CODE + 3] = (uint8_t)(EMU_W32_SEH_EXCEPTION_INT_DIVIDE_BY_ZERO >> 24);
	/* ExceptionAddress = faulting instruction address */
	buf[EXC_OFF_ADDRESS + 0] = (uint8_t)(fault_eip);
	buf[EXC_OFF_ADDRESS + 1] = (uint8_t)(fault_eip >> 8);
	buf[EXC_OFF_ADDRESS + 2] = (uint8_t)(fault_eip >> 16);
	buf[EXC_OFF_ADDRESS + 3] = (uint8_t)(fault_eip >> 24);
	/* Flags, nested record and parameter count stay zero. */
	emu_memory_write_block(run->mem, run->exc_record_addr, buf, sizeof buf);
}

static void build_context(struct seh_run *run, const struct seh_snapshot *snap)
{
	uint8_t buf[CONTEXT_SIZE];

	memset(buf, 0, sizeof buf);
	buf[CONTEXT_OFF_FLAGS + 0] = (uint8_t)(CONTEXT_FULL_FLAGS);
	buf[CONTEXT_OFF_FLAGS + 1] = (uint8_t)(CONTEXT_FULL_FLAGS >> 8);
	buf[CONTEXT_OFF_FLAGS + 2] = (uint8_t)(CONTEXT_FULL_FLAGS >> 16);
	buf[CONTEXT_OFF_FLAGS + 3] = (uint8_t)(CONTEXT_FULL_FLAGS >> 24);
	emu_memory_write_block(run->mem, run->context_addr, buf, sizeof buf);

	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EDI, snap->regs[edi]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_ESI, snap->regs[esi]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EBX, snap->regs[ebx]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EDX, snap->regs[edx]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_ECX, snap->regs[ecx]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EAX, snap->regs[eax]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EBP, snap->regs[ebp]);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EIP, snap->eip);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_EFLAGS, snap->eflags);
	emu_memory_write_dword(run->mem, run->context_addr + CONTEXT_OFF_ESP, snap->regs[esp]);
}

/* Apply the handler-editable CONTEXT back to the CPU. */
static void apply_context(struct seh_run *run)
{
	struct emu_memory *mem = run->mem;
	uint32_t base = run->context_addr;
	uint32_t value;

#define SEH_READ_REG(reg, off) \
	do { \
		if (emu_memory_read_dword(mem, base + (off), &value) != 0) \
			value = 0; \
		emu_cpu_reg32_set(run->cpu, reg, value); \
	} while (0)

	SEH_READ_REG(edi, CONTEXT_OFF_EDI);
	SEH_READ_REG(esi, CONTEXT_OFF_ESI);
	SEH_READ_REG(ebx, CONTEXT_OFF_EBX);
	SEH_READ_REG(edx, CONTEXT_OFF_EDX);
	SEH_READ_REG(ecx, CONTEXT_OFF_ECX);
	SEH_READ_REG(eax, CONTEXT_OFF_EAX);
	SEH_READ_REG(ebp, CONTEXT_OFF_EBP);
	SEH_READ_REG(esp, CONTEXT_OFF_ESP);
#undef SEH_READ_REG

	if (emu_memory_read_dword(mem, base + CONTEXT_OFF_EIP, &value) != 0)
		value = 0;
	emu_cpu_eip_set(run->cpu, value);
	if (emu_memory_read_dword(mem, base + CONTEXT_OFF_EFLAGS, &value) != 0)
		value = 0;
	emu_cpu_eflags_set(run->cpu, value);
}

static int seen_contains(struct seh_run *run, uint32_t record)
{
	uint32_t i;
	for (i = 0; i < run->seen_count; i++)
	{
		if (run->seen[i] == record)
			return 1;
	}
	return 0;
}

static int seen_add(struct seh_run *run, uint32_t record)
{
	uint32_t *grown;
	if (run->seen_count == run->seen_cap)
	{
		uint32_t newcap = run->seen_cap ? run->seen_cap * 2 : 8;
		grown = realloc(run->seen, newcap * sizeof(uint32_t));
		if (grown == NULL)
			return -1;
		run->seen = grown;
		run->seen_cap = newcap;
	}
	run->seen[run->seen_count++] = record;
	return 0;
}

/*
 * Validate one registration record and, when it carries a real handler,
 * enter it. Returns 1 when a handler was entered, 0 when the search
 * terminated (reason recorded in the report), -1 on allocation failure.
 */
static int enter_or_advance(struct seh_run *run, uint32_t record)
{
	uint32_t next, handler;
	uint32_t frame_esp;

	if (record == W32_SEH_CHAIN_END)
	{
		report_set_reason(run, EMU_W32_SEH_UNHANDLED);
		return 0;
	}

	/* unaligned record, or one whose Next/Handler dwords would wrap */
	if ((record & 3u) != 0 || record > 0xffffffffu - 7u)
	{
		report_set_reason(run, EMU_W32_SEH_BAD_CHAIN);
		return 0;
	}

	/* cycle: the same registration record must not be entered twice */
	if (seen_contains(run, record))
	{
		report_set_reason(run, EMU_W32_SEH_BAD_CHAIN);
		return 0;
	}

	if (emu_memory_read_dword(run->mem, record, &next) != 0 ||
	    emu_memory_read_dword(run->mem, record + 4, &handler) != 0)
	{
		report_set_reason(run, EMU_W32_SEH_BAD_CHAIN);
		return 0;
	}

	if (handler == W32_SEH_DEFAULT_HANDLER)
	{
		report_set_reason(run, EMU_W32_SEH_UNHANDLED);
		return 0;
	}

	if (run->report->handlers_entered >= run->opt->max_handlers)
	{
		report_set_reason(run, EMU_W32_SEH_BUDGET);
		return 0;
	}

	if (seen_add(run, record) != 0 ||
	    attempt_add(run, record, handler, next) != 0)
		return -1;

	/* every handler gets the original fault context, never an edited one */
	build_context(run, &run->fault);

	frame_esp = run->opt->scratch_base + run->opt->scratch_size - SEH_FRAME_SIZE;
	emu_memory_write_dword(run->mem, frame_esp + 0,  run->retaddr);
	emu_memory_write_dword(run->mem, frame_esp + 4,  run->exc_record_addr);
	emu_memory_write_dword(run->mem, frame_esp + 8,  record);
	emu_memory_write_dword(run->mem, frame_esp + 12, run->context_addr);
	emu_memory_write_dword(run->mem, frame_esp + 16, 0);

	emu_cpu_reg32_set(run->cpu, esp, frame_esp);
	emu_cpu_eip_set(run->cpu, handler);

	run->in_handler = 1;
	run->cursor = next;
	run->report->handlers_entered++;
	return 1;
}

/* Read FS:[0], the head of the registration chain. */
static int read_fs_head(struct seh_run *run, uint32_t *head)
{
	enum emu_segment saved = emu_memory_segment_get(run->mem);
	int rc;
	emu_memory_segment_select(run->mem, s_fs);
	rc = emu_memory_read_dword(run->mem, 0, head);
	emu_memory_segment_select(run->mem, saved);
	return rc;
}

static void finalize_report(struct seh_run *run)
{
	int r;
	for (r = 0; r < 8; r++)
		run->report->regs[r] = emu_cpu_reg32_get(run->cpu, r);
	run->report->eip = emu_cpu_eip_get(run->cpu);
	run->report->eflags = emu_cpu_eflags_get(run->cpu);
	run->report->steps = run->steps;
}

int emu_env_w32_seh_run(struct emu_env *env,
                        const struct emu_env_w32_seh_options *options,
                        struct emu_env_w32_seh_report **report_out)
{
	struct seh_run run;
	struct emu_env_w32_seh_report *report;
	uint32_t fs_head;

	if (env == NULL || options == NULL || report_out == NULL)
		return -1;
	if (options->scratch_size < 4096)
		return -1;
	if (options->scratch_base > 0xffffffffu - options->scratch_size + 1u)
		return -1;

	report = calloc(1, sizeof(*report));
	if (report == NULL)
		return -1;

	memset(&run, 0, sizeof run);
	run.emu = env->emu;
	run.cpu = emu_cpu_get(env->emu);
	run.mem = emu_memory_get(env->emu);
	run.opt = options;
	run.report = report;
	run.in_handler = 0;
	run.exc_record_addr = options->scratch_base;
	run.context_addr = options->scratch_base + EXC_RECORD_SIZE;
	/* one-past-scratch sentinel: no guest code can live there */
	run.retaddr = options->scratch_base + options->scratch_size;
	run.cursor = W32_SEH_CHAIN_END;

	for (;;)
	{
		uint32_t eip = emu_cpu_eip_get(run.cpu);
		struct seh_snapshot pre;
		int32_t parse_rc, step_rc;
		int entered;

		/* stop before fetching the instruction at stop_eip */
		if (eip == options->stop_eip)
		{
			report_set_reason(&run, EMU_W32_SEH_STOP_EIP);
			break;
		}

		/* handler returned through the internal frame */
		if (run.in_handler && eip == run.retaddr)
		{
			uint32_t disposition = emu_cpu_reg32_get(run.cpu, eax);
			struct emu_env_w32_seh_attempt *last;

			run.in_handler = 0;
			last = &report->attempts[report->attempt_count - 1];
			last->returned = 1;
			last->disposition = disposition;

			if (disposition == EMU_W32_SEH_EXCEPTION_CONTINUE_EXECUTION)
			{
				apply_context(&run);
				continue;
			}
			if (disposition == EMU_W32_SEH_EXCEPTION_CONTINUE_SEARCH)
			{
				entered = enter_or_advance(&run, run.cursor);
				if (entered < 0)
				{
					emu_env_w32_seh_report_free(report);
					return -1;
				}
				if (entered == 0)
					break;
				continue;
			}

			report_set_reason(&run, EMU_W32_SEH_ILLEGAL_DISPOSITION);
			break;
		}

		if (run.steps >= options->max_steps)
		{
			report_set_reason(&run, EMU_W32_SEH_BUDGET);
			break;
		}

		/* pre-decode snapshot: fault address and CONTEXT come from here */
		snapshot_take(&run, &pre);
		run.steps++;

		/*
		 * Clear any stale error so a divide-by-zero classification can
		 * only come from the instruction executed in this iteration.
		 */
		emu_errno_set(run.emu, 0);
		parse_rc = emu_cpu_parse(run.cpu);
		if (parse_rc != 0)
		{
			report_set_reason(&run, EMU_W32_SEH_UNSUPPORTED);
			break;
		}

		step_rc = emu_cpu_step(run.cpu);
		if (step_rc != 0)
		{
			if (emu_errno(run.emu) == EMU_ERRNO_INT_DIVIDE_BY_ZERO)
			{
				if (run.in_handler)
				{
					/* faults inside handlers are never re-dispatched */
					report_set_reason(&run, EMU_W32_SEH_HANDLER_FAULT);
					break;
				}

				run.fault = pre;
				if (!run.fault_recorded)
				{
					report->fault_eip = pre.eip;
					run.fault_recorded = 1;
				}

				build_exception_record(&run, pre.eip);

				if (read_fs_head(&run, &fs_head) != 0)
				{
					report_set_reason(&run, EMU_W32_SEH_BAD_CHAIN);
					break;
				}

				/*
				 * A fresh guest fault starts a new dispatch walk; the
				 * shared step/handler budgets still bound the whole run.
				 */
				run.seen_count = 0;
				run.cursor = fs_head;

				entered = enter_or_advance(&run, run.cursor);
				if (entered < 0)
				{
					emu_env_w32_seh_report_free(report);
					return -1;
				}
				if (entered == 0)
					break;
				continue;
			}

			/* quotient overflow, unknown opcode, access failure, ... */
			report_set_reason(&run, EMU_W32_SEH_UNSUPPORTED);
			break;
		}
	}

	finalize_report(&run);
	free(run.seen);
	*report_out = report;
	return 0;
}
