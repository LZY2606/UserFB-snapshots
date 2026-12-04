/****************************************************************************
*
* Internal interface between the real execution loop (decode.c / ops.c)
* and the schedulable external IRQ replay implementation (irq.c).
*
* Programs outside the library use the public API in x86emu.h.
*
****************************************************************************/

#ifndef __X86EMU_IRQ_INT_H
#define __X86EMU_IRQ_INT_H

#include "x86emu.h"

/* Action returned by x86emu_irq_top() at the top of a loop iteration. */
#define IRQ_TOP_DECODE	0	/* run the normal prefix/decode/execute path */
#define IRQ_TOP_TAIL	1	/* a suspended REP was resumed; jump to tail */
#define IRQ_TOP_BREAK	2	/* terminate x86emu_run_loop() now */

/* The real execution loop body, formerly x86emu_run() itself. */
unsigned x86emu_run_loop(x86emu_t *emu, unsigned flags);

/* Real-mode IVT/stack/IRET interrupt entry with an explicit restart
 * frame.  Used by the scheduled IRQ path so mid-REP delivery pushes the
 * address of the REP prefix while ordinary boundaries push the next
 * instruction. */
void x86emu_irq_dispatch(x86emu_t *emu, u8 nr, u16 ret_cs, u32 ret_eip);

/* Per-run lifecycle hooks (all safe to call with emu->irq == NULL). */
void x86emu_irq_reset(x86emu_t *emu);
void x86emu_irq_free(struct x86emu_irq_state *q);
struct x86emu_irq_state *x86emu_irq_clone(const struct x86emu_irq_state *q);

/* Top-of-iteration boundary: parked-HLT wake, due-event delivery and
 * budget pre-check, plus resumption of a budget-suspended REP. */
int x86emu_irq_top(x86emu_t *emu);

/* Post-instruction commit accounting for an ordinary (non-REP) opcode. */
void x86emu_irq_after_op(x86emu_t *emu, u8 op1);

/* Take over a REP string instruction whose prefix set _MODE_REP.
 * Runs elements one by one with commit counting and IRQ boundaries. */
int x86emu_irq_rep_dispatch(x86emu_t *emu, u8 op);

/* HLT / stop / window hooks called from the opcode handlers and loop. */
void x86emu_irq_hlt_note(x86emu_t *emu);
int x86emu_irq_hlt_boundary(x86emu_t *emu);
int x86emu_irq_stop_requested(x86emu_t *emu);
void x86emu_irq_user_stop(x86emu_t *emu);
int x86emu_irq_ss_reject(x86emu_t *emu);
void x86emu_irq_ss_armed(x86emu_t *emu);
void x86emu_irq_sti_armed(x86emu_t *emu);

#endif /* __X86EMU_IRQ_INT_H */
