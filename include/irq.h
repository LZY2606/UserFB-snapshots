/****************************************************************************
*
* Realmode X86 Emulator Library - schedulable external IRQ replay
*
* Internal hooks between the execution core (decode.c/ops.c/api.c) and
* irq.c.  Every hook is a no-op unless x86emu_irq_enable() has run, so
* the legacy x86emu_run() path is byte-for-byte the old behaviour.
*
****************************************************************************/

#ifndef __X86EMU_IRQ_INT_H
#define __X86EMU_IRQ_INT_H

#include "x86emu.h"

#ifdef  __cplusplus
extern "C" {
#endif

/* Lifetime hooks called from api.c. */
void x86emu_irq_reset(x86emu_t *emu);              /* free state, emu->irq = NULL */
void x86emu_irq_free(x86emu_t *emu);               /* free state (x86emu_done) */
struct x86emu_irq_state *x86emu_irq_clone(const struct x86emu_irq_state *src);

/* Called from x86emu_stop(): record an explicit stop. */
void x86emu_irq_on_stop(x86emu_t *emu);

/* STI executed while IF was 0: open the one-instruction interrupt window. */
void x86emu_irq_note_sti(x86emu_t *emu);

/*
 * Guard at the side-effect-free entry of MOV SS / POP SS.  Returns 1 when
 * a still-open window meets a second SS load: the run is terminated with
 * X86EMU_IRQ_R_CHAIN and the caller must return without touching SS/SP.
 */
int x86emu_irq_ss_guard(x86emu_t *emu);

/* A successful MOV SS / POP SS established a window. */
void x86emu_irq_note_ss(x86emu_t *emu);

/*
 * HLT instruction reached its handler.  Returns 1 when the IRQ
 * scheduler owns the HLT boundary (it decides wake vs wait in the
 * tail hook); returns 0 when the legacy x86emu_stop() path must run.
 */
int x86emu_irq_note_hlt(x86emu_t *emu);

/* REP string handler is entering its repeat branch (accounting is per element). */
void x86emu_irq_rep_begin(x86emu_t *emu);

/*
 * One REP commit boundary: either one completed element, or the single
 * no-op boundary of a zero-count REP (finished=1).  finished is 1 when the
 * repetition has already ended by count or REPE/REPNE condition.
 * Returns nonzero when the REP loop must unwind now (IRQ delivered into
 * the pending-interrupt slot, budget stop or chain/error stop).
 */
int x86emu_irq_rep_tick(x86emu_t *emu, int finished);

/*
 * Tail hook for one top-level instruction, immediately before
 * handle_interrupt().  Accounts ordinary instructions, consumes the
 * window at the consuming unit boundary, services HLT and runs the
 * pre-interrupt pump.  REP instructions already accounted their
 * elements via x86emu_irq_rep_tick().
 */
void x86emu_irq_after_insn(x86emu_t *emu);

/*
 * Boundary pump at the start of an x86emu_run_irq() call, before the
 * core loop runs: delivers one already-allowed due event directly
 * (including a budget-paused mid-REP restart context).
 */
void x86emu_irq_run_begin(x86emu_t *emu);

/*
 * Deliver an external IRQ through the real IVT/push/IRET machinery now
 * (decode.c wrapper around generate_int()).  restart selects the
 * INTR_MODE_RESTART return address (saved_cs/saved_eip = REP start).
 */
void x86emu_irq_deliver_now(x86emu_t *emu, u8 vector, int restart);

#ifdef  __cplusplus
}
#endif

#endif /* __X86EMU_IRQ_INT_H */
