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

#ifndef HAVE_EMU_ENV_W32_SEH
#define HAVE_EMU_ENV_W32_SEH

#include <stdint.h>
#include <stddef.h>

struct emu_env;

/* Exception status code used in EXCEPTION_RECORD.ExceptionCode. */
#define EMU_W32_SEH_EXCEPTION_INT_DIVIDE_BY_ZERO 0xc0000094u

/* SEH handler dispositions (value returned in EAX). */
#define EMU_W32_SEH_EXCEPTION_CONTINUE_EXECUTION 0u
#define EMU_W32_SEH_EXCEPTION_CONTINUE_SEARCH    1u

/**
 * Why an emu_env_w32_seh_run() invocation terminated.
 */
enum emu_env_w32_seh_reason
{
	/* stopped at options->stop_eip before fetching that instruction */
	EMU_W32_SEH_STOP_EIP = 0,
	/* chain reached 0xffffffff or the default handler 0x7c800abc */
	EMU_W32_SEH_UNHANDLED,
	/* unaligned, unreadable, wrapping or duplicated registration record */
	EMU_W32_SEH_BAD_CHAIN,
	/* a handler faulted with another integer divide by zero */
	EMU_W32_SEH_HANDLER_FAULT,
	/* any other CPU decode/execution failure */
	EMU_W32_SEH_UNSUPPORTED,
	/* step or handler budget exhausted while more work was needed */
	EMU_W32_SEH_BUDGET,
	/* handler returned a disposition other than 0 or 1 */
	EMU_W32_SEH_ILLEGAL_DISPOSITION,
	/* invalid run arguments */
	EMU_W32_SEH_BAD_ARGUMENT,
};

/**
 * Input parameters for emu_env_w32_seh_run().
 *
 * The caller has already set up the CPU registers, the FS registration
 * chain and the guest memory. scratch_base/scratch_size describe a
 * reserved, readable and writable region of at least 4096 bytes which
 * does not overlap the code, the original guest stack or the SEH chain.
 */
struct emu_env_w32_seh_options
{
	uint32_t scratch_base;
	uint32_t scratch_size;
	uint32_t stop_eip;
	uint32_t max_steps;
	uint32_t max_handlers;
};

/**
 * One handler invocation recorded in the report.
 */
struct emu_env_w32_seh_attempt
{
	/* address of the FS registration record */
	uint32_t record;
	/* handler address taken from the record */
	uint32_t handler;
	/* Next pointer sampled before the handler was entered */
	uint32_t next;
	/* EAX disposition when the handler returned; 0 when returned == 0 */
	uint32_t disposition;
	/* 1 when the handler executed RET to the internal address, else 0 */
	int returned;
};

/**
 * Independent result record. The report owns all of its storage and
 * stays readable after the emu/env has been freed.
 */
struct emu_env_w32_seh_report
{
	/* one of enum emu_env_w32_seh_reason */
	int reason;
	/* pre-decode EIP of the first divide-by-zero fault; 0 if none */
	uint32_t fault_eip;
	/* total number of decode attempts, including failed ones */
	uint32_t steps;
	/* number of handlers actually entered */
	uint32_t handlers_entered;
	/* number of entries in attempts */
	uint32_t attempt_count;
	/* one entry per handler that was entered */
	struct emu_env_w32_seh_attempt *attempts;
	/* final CPU state */
	uint32_t regs[8];
	uint32_t eip;
	uint32_t eflags;
};

/**
 * Selective Win32 SEH run.
 *
 * Execution starts at the CPU's current EIP and is driven by the same
 * emu_cpu_parse()/emu_cpu_step() interpreter as ordinary guest code.
 * Only integer divide-by-zero faults of DIV/IDIV are dispatched as
 * exception 0xc0000094 through the FS:[0] registration chain. A stop
 * at stop_eip succeeds before the instruction there is fetched.
 *
 * @return 0 on success (the report itself describes the outcome),
 *        -1 on bad arguments or out of memory.
 */
int emu_env_w32_seh_run(struct emu_env *env,
                        const struct emu_env_w32_seh_options *options,
                        struct emu_env_w32_seh_report **report_out);

/**
 * Free a report produced by emu_env_w32_seh_run(). Accepts NULL.
 */
void emu_env_w32_seh_report_free(struct emu_env_w32_seh_report *report);

#endif /* HAVE_EMU_ENV_W32_SEH */
