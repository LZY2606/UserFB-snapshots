/****************************************************************************
*
* Realmode X86 Emulator Library - schedulable external maskable IRQ replay
*
* Copyright (c) 2026 Task environment
*
*  ========================================================================
*
*  Permission to use, copy, modify, distribute, and sell this software and
*  its documentation for any purpose is hereby granted without fee,
*  provided that the above copyright notice appear in all copies and that
*  both that copyright notice and this permission notice appear in
*  supporting documentation, and that the name of the authors not be used
*  in advertising or publicity pertaining to distribution of the software
*  without specific, written prior permission.  The authors makes no
*  representations about the suitability of this software for any purpose.
*  It is provided "as is" without express or implied warranty.
*
*  ========================================================================
*
* Description:
*   Per-emulator copied-in event queue, logical commit counting, the
*   Intel IA-32 interrupt window (STI / MOV SS / POP SS) and the
*   budgeted run entry point.  Delivery itself reuses the real IVT,
*   stack frame and IRET machinery in decode.c / ops.c.
*
****************************************************************************/


#include "include/x86emu_int.h"


/*----------------------------- Internal state ----------------------------*/

typedef struct {
  u64 due;
  u64 id;
  u64 seq;          /* monotonic enqueue order */
  u8  vector;
} irq_entry_t;

struct x86emu_irq_state {
  irq_entry_t *e;
  size_t n, cap;
  u64 next_seq;

  u64 count;            /* logical commit count, persists across runs */
  u64 delivered;        /* lifetime deliveries */
  u64 delivered_run;    /* deliveries in the current run */

  u64 budget_cap;       /* commit-unit cap for the current run */
  u64 budget_used;       /* commit units used in the current run */

  /*
   * Interrupt window.  When an opening STI (IF 0->1) or successful
   * MOV SS/POP SS commits, the window must be consumed by the next
   * commit unit.  window_consume_at is the logical count at whose
   * boundary the window is cleared; 0 means no open window.
   */
  u64 window_consume_at;

  /* Budget pause in the middle of a REP after at least one element. */
  unsigned rep_suspended:1;
  u32 rep_restart_eip;
  u16 rep_restart_cs;

  /* Latch for the top-level instruction tail hook. */
  unsigned rep_top:1;
  unsigned hlt_seen:1;
  unsigned chain_abort:1;
  unsigned stop_requested:1;
  unsigned enabled:1;

  unsigned reason;      /* X86EMU_IRQ_R_* for the last/active run */

  u8  last_vector;
  u64 last_id;
};


/*------------------------------ Small helpers -----------------------------*/

static void irq_halt_direct(x86emu_t *emu)
{
  /*
   * Like x86emu_stop() but without marking an explicit caller stop:
   * budget / window-chain / HLT-wait terminations are resumable or are
   * the normal end of the replay program.
   */
  emu->x86.mode |= _MODE_HALTED;
}

static struct x86emu_irq_state *irq_state(x86emu_t *emu)
{
  return emu ? emu->irq : NULL;
}

/*
 * Pick the pending event with the smallest (due, enqueue seq).
 * When due_only is set, events with due > count are skipped.
 * Returns the array index, or -1.
 */
static int irq_pick(const struct x86emu_irq_state *q, u64 count, int due_only)
{
  int best = -1;
  size_t i;

  for(i = 0; i < q->n; i++) {
    if(due_only && q->e[i].due > count) continue;
    if(best < 0) {
      best = (int) i;
      continue;
    }
    if(q->e[i].due < q->e[best].due ||
       (q->e[i].due == q->e[best].due && q->e[i].seq < q->e[best].seq)) {
      best = (int) i;
    }
  }

  return best;
}

static void irq_remove(struct x86emu_irq_state *q, int idx)
{
  if(idx < 0 || (size_t) idx >= q->n) return;
  memmove(&q->e[idx], &q->e[idx + 1], (q->n - (size_t) idx - 1) * sizeof *q->e);
  q->n--;
}

static void irq_note_delivery(struct x86emu_irq_state *q, const irq_entry_t *ev)
{
  q->delivered++;
  q->delivered_run++;
  q->last_vector = ev->vector;
  q->last_id = ev->id;
}

/*
 * Raise the selected event into the emulator's pending-interrupt slot.
 * The core loop's handle_interrupt() performs the real IVT push/jump.
 * restart requests the INTR_MODE_RESTART return address (REP start).
 */
static void irq_raise_event(x86emu_t *emu, struct x86emu_irq_state *q, int idx, int restart)
{
  irq_entry_t ev = q->e[idx];

  irq_remove(q, idx);
  irq_note_delivery(q, &ev);

  x86emu_intr_raise(emu, ev.vector,
                    INTR_TYPE_SOFT | (restart ? INTR_MODE_RESTART : 0), 0);
}

/*----------------------------- Lifetime API -------------------------------*/

API_SYM int x86emu_irq_enable(x86emu_t *emu)
{
  struct x86emu_irq_state *q;

  if(!emu) return X86EMU_IRQ_E_PARAM;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_E_MODE;

  q = emu->irq;
  if(!q) {
    q = calloc(1, sizeof *q);
    if(!q) return X86EMU_IRQ_E_NOMEM;
    emu->irq = q;
  }

  q->enabled = 1;
  return X86EMU_IRQ_OK;
}

API_SYM int x86emu_irq_add_batch(x86emu_t *emu, const x86emu_irq_event_t *evs, size_t n)
{
  struct x86emu_irq_state *q;
  size_t i, j, need, newcap;
  irq_entry_t *np;

  if(!emu) return X86EMU_IRQ_E_PARAM;
  q = emu->irq;
  if(!q || !q->enabled) return X86EMU_IRQ_E_DISABLED;
  if(n == 0) return X86EMU_IRQ_OK;
  if(!evs) return X86EMU_IRQ_E_PARAM;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_E_MODE;

  /* Validate everything before touching the queue (atomic enqueue). */
  for(i = 0; i < n; i++) {
    for(j = 0; j < q->n; j++) {
      if(q->e[j].id == evs[i].id) return X86EMU_IRQ_E_DUP_ID;
    }
    for(j = 0; j < i; j++) {
      if(evs[j].id == evs[i].id) return X86EMU_IRQ_E_DUP_ID;
    }
  }

  need = q->n + n;
  if(need > q->cap) {
    newcap = q->cap ? q->cap : 8;
    while(newcap < need) {
      if(newcap > (size_t) -1 / 2) { newcap = need; break; }
      newcap <<= 1;
    }
    np = realloc(q->e, newcap * sizeof *q->e);
    if(!np) return X86EMU_IRQ_E_NOMEM;   /* old queue still valid */
    q->e = np;
    q->cap = newcap;
  }

  for(i = 0; i < n; i++) {
    q->e[q->n].due = evs[i].due;
    q->e[q->n].id = evs[i].id;
    q->e[q->n].seq = q->next_seq++;
    q->e[q->n].vector = evs[i].vector;
    q->n++;
  }

  return X86EMU_IRQ_OK;
}

API_SYM int x86emu_irq_add(x86emu_t *emu, const x86emu_irq_event_t *ev)
{
  if(!ev) return X86EMU_IRQ_E_PARAM;
  return x86emu_irq_add_batch(emu, ev, 1);
}

API_SYM size_t x86emu_irq_pending(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);
  return q ? q->n : 0;
}

API_SYM u64 x86emu_irq_count(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);
  return q ? q->count : 0;
}

void x86emu_irq_reset(x86emu_t *emu)
{
  if(!emu) return;
  if(emu->irq) {
    free(emu->irq->e);
    free(emu->irq);
    emu->irq = NULL;
  }
}

void x86emu_irq_free(x86emu_t *emu)
{
  x86emu_irq_reset(emu);
}

struct x86emu_irq_state *x86emu_irq_clone(const struct x86emu_irq_state *src)
{
  struct x86emu_irq_state *dst;

  if(!src) return NULL;

  dst = calloc(1, sizeof *dst);
  if(!dst) return NULL;

  *dst = *src;
  dst->e = NULL;
  dst->n = dst->cap = 0;

  if(src->n) {
    dst->e = malloc(src->cap * sizeof *dst->e);
    if(!dst->e) {
      free(dst);
      return NULL;
    }
    memcpy(dst->e, src->e, src->n * sizeof *dst->e);
    dst->n = src->n;
    dst->cap = src->cap;
  }

  return dst;
}


/*------------------------------ Core hooks ---------------------------------*/

void x86emu_irq_on_stop(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return;

  q->stop_requested = 1;
  if(q->reason == X86EMU_IRQ_R_RUNNING) q->reason = X86EMU_IRQ_R_STOP;
}

void x86emu_irq_note_sti(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return;

  /* The caller invokes this before SET_FLAG(F_IF), so R_FLG still holds
     the old value.  Only a real 0 -> 1 transition opens a window; an
     STI with IF already set (e.g. STI; STI) must not refresh it. */
  if(!(emu->x86.R_FLG & FB_IF)) {
    q->window_consume_at = q->count + 2;
  }
}

void x86emu_irq_note_ss(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return;

  /* Successful MOV SS / POP SS: the next commit unit consumes the
     window (same timing as STI's 0 -> 1 edge). */
  q->window_consume_at = q->count + 2;
}

int x86emu_irq_note_hlt(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return 0;

  /* The HLT commit accounting and wake/wait decision happen in the
     instruction tail hook (x86emu_irq_after_insn). */
  q->hlt_seen = 1;
  return 1;
}

int x86emu_irq_ss_guard(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return 0;
  if(q->stop_requested) return 1;

  /*
   * A window opened by STI or a previous SS load is still valid when
   * another MOV SS/POP SS is about to execute.  The delayed SS-load
   * interrupt suppression is not extended for this round: reject the
   * chain before the instruction's side effects and report it.
   */
  if(q->window_consume_at != 0 && q->count < q->window_consume_at) {
    q->reason = X86EMU_IRQ_R_CHAIN;
    q->chain_abort = 1;
    irq_halt_direct(emu);
    return 1;
  }

  return 0;
}

void x86emu_irq_rep_begin(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);

  if(!q || !q->enabled) return;
  q->rep_top = 1;
}

int x86emu_irq_rep_tick(x86emu_t *emu, int finished)
{
  struct x86emu_irq_state *q = irq_state(emu);
  int idx;

  if(!q || !q->enabled) return 0;

  /* One committed REP element (or one zero-count REP no-op). */
  q->count++;
  q->budget_used++;

  if(q->window_consume_at && q->count >= q->window_consume_at) {
    q->window_consume_at = 0;
  }

  /* Budget exhaustion has priority: return without delivering. */
  if(q->budget_used >= q->budget_cap) {
    q->reason = X86EMU_IRQ_R_BUDGET;
    if(!finished) {
      /* Paused between elements: remember the REP restart context so
         the next run either delivers the backlog with a RESTART frame
         or rewinds to the REP start and continues the remainder. */
      q->rep_suspended = 1;
      q->rep_restart_eip = emu->x86.saved_eip;
      q->rep_restart_cs = emu->x86.saved_cs;
    }
    else {
      q->rep_suspended = 0;
    }
    irq_halt_direct(emu);
    return 1;
  }

  /* An existing fault/soft interrupt is handled by the core first. */
  if(emu->x86.intr_type) return 1;

  idx = irq_pick(q, q->count, 1);
  if(idx >= 0 && (emu->x86.R_FLG & FB_IF) && q->window_consume_at == 0) {
    /*
     * Mid-REP with elements remaining: the pushed return CS:IP must
     * point at the prefix-bearing REP start (INTR_MODE_RESTART uses
     * saved_cs/saved_eip captured at the top of the core loop).
     * If the repetition already ended by count/condition, the return
     * address is the following instruction (plain delivery).
     */
    irq_raise_event(emu, q, idx, !finished);
    return 1;
  }

  return 0;
}

/* HLT boundary handling: wake from a future due event or park. */
static void irq_hlt_boundary(x86emu_t *emu, struct x86emu_irq_state *q)
{
  int idx;

  if(q->stop_requested) {
    q->reason = X86EMU_IRQ_R_STOP;
    irq_halt_direct(emu);
    return;
  }

  if(emu->x86.R_FLG & FB_IF) {
    /* Earliest event regardless of due: HLT may advance the logical
       clock to a future due (a wake), without charging commit units. */
    idx = irq_pick(q, q->count, 0);
    if(idx >= 0) {
      irq_entry_t ev = q->e[idx];

      if(ev.due > q->count) q->count = ev.due;

      irq_remove(q, idx);
      irq_note_delivery(q, &ev);

      /* Return after HLT: current R_EIP already points past HLT. */
      x86emu_intr_raise(emu, ev.vector, INTR_TYPE_SOFT, 0);
      return;
    }
  }

  /* No wakeable event (IF clear or queue empty): explicit wait reason,
     never a busy loop. */
  q->reason = X86EMU_IRQ_R_HALT;
  irq_halt_direct(emu);
}

void x86emu_irq_after_insn(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);
  int idx;

  if(!q || !q->enabled) return;

  /* Rejected SS chain instruction made no architectural commit. */
  if(q->chain_abort) {
    q->chain_abort = 0;
    return;
  }

  /* REP instructions account their elements (and zero-count no-op)
     inside the string-op loops; the top-level instruction adds nothing. */
  if(q->rep_top) {
    q->rep_top = 0;
    return;
  }

  /* Ordinary instruction commit. */
  q->count++;
  q->budget_used++;

  if(q->window_consume_at && q->count >= q->window_consume_at) {
    q->window_consume_at = 0;
  }

  if(q->budget_used >= q->budget_cap) {
    q->reason = X86EMU_IRQ_R_BUDGET;
    q->rep_suspended = 0;
    irq_halt_direct(emu);
    return;
  }

  if(q->hlt_seen) {
    q->hlt_seen = 0;
    irq_hlt_boundary(emu, q);
    return;
  }

  if(emu->x86.intr_type) return;

  idx = irq_pick(q, q->count, 1);
  if(idx >= 0 && (emu->x86.R_FLG & FB_IF) && q->window_consume_at == 0) {
    /* Ordinary boundary: return to the instruction following the one
       that just committed (R_EIP already advanced past it). */
    irq_raise_event(emu, q, idx, 0);
  }
}

void x86emu_irq_run_begin(x86emu_t *emu)
{
  struct x86emu_irq_state *q = irq_state(emu);
  int idx;

  if(!q || !q->enabled) return;
  if(q->stop_requested) return;

  if(q->rep_suspended) {
    /*
     * A previous budget slice stopped between REP elements.  First
     * honour an already-allowed due event (it gets a REP-restart
     * frame delivered right now, before the core loop touches EIP);
     * otherwise rewind the core to the REP start so the remaining
     * CX/ECX elements execute on this run.
     */
    idx = irq_pick(q, q->count, 1);
    if(idx >= 0 && (emu->x86.R_FLG & FB_IF) && q->window_consume_at == 0) {
      irq_entry_t ev = q->e[idx];

      emu->x86.saved_eip = q->rep_restart_eip;
      emu->x86.saved_cs = q->rep_restart_cs;
      q->rep_suspended = 0;

      irq_remove(q, idx);
      irq_note_delivery(q, &ev);
      x86emu_irq_deliver_now(emu, ev.vector, 1);
      return;
    }

    /* No event to deliver now: resume the REP at its prefix start. */
    x86emu_set_seg_register(emu, emu->x86.R_CS_SEL, q->rep_restart_cs);
    emu->x86.R_EIP = q->rep_restart_eip;
    q->rep_suspended = 0;
    return;
  }

  /* Fresh run at an ordinary boundary: process one already-allowed
     due event before the next commit unit. */
  idx = irq_pick(q, q->count, 1);
  if(idx >= 0 && (emu->x86.R_FLG & FB_IF) && q->window_consume_at == 0) {
    irq_entry_t ev = q->e[idx];
    irq_remove(q, idx);
    irq_note_delivery(q, &ev);
    x86emu_irq_deliver_now(emu, ev.vector, 0);
  }
}


/*------------------------------- Run entry --------------------------------*/

static void irq_fill_info(const struct x86emu_irq_state *q, x86emu_irq_info_t *info)
{
  int idx;

  if(!info) return;

  memset(info, 0, sizeof *info);
  info->reason = q->reason;
  info->count = q->count;
  info->units = q->budget_used;
  info->delivered = q->delivered;
  info->delivered_run = q->delivered_run;
  info->pending = q->n;
  info->next_due = (u64) -1;
  info->last_vector = q->last_vector;
  info->last_id = q->last_id;

  idx = irq_pick(q, q->count, 0);
  if(idx >= 0) info->next_due = q->e[idx].due;
}

API_SYM unsigned x86emu_run_irq(x86emu_t *emu, u64 budget, x86emu_irq_info_t *info)
{
  struct x86emu_irq_state *q;
  unsigned rs;

  if(!emu) {
    if(info) memset(info, 0, sizeof *info), info->reason = X86EMU_IRQ_R_PARAM;
    return X86EMU_IRQ_R_PARAM;
  }

  q = emu->irq;
  if(!q || !q->enabled || MODE_PROTECTED(emu)) {
    if(info) memset(info, 0, sizeof *info), info->reason = X86EMU_IRQ_R_MODE;
    return X86EMU_IRQ_R_MODE;
  }

  q->budget_cap = budget;
  q->budget_used = 0;
  q->delivered_run = 0;
  q->reason = X86EMU_IRQ_R_RUNNING;
  q->chain_abort = 0;
  q->hlt_seen = 0;
  q->rep_top = 0;

  if(q->stop_requested) {
    q->reason = X86EMU_IRQ_R_STOP;
    irq_fill_info(q, info);
    return X86EMU_IRQ_R_STOP;
  }

  if(budget == 0) {
    q->reason = X86EMU_IRQ_R_BUDGET;
    irq_fill_info(q, info);
    return X86EMU_IRQ_R_BUDGET;
  }

  /* Process events already allowed at the resume boundary, and rewind
     a budget-paused REP if no event is due. */
  x86emu_irq_run_begin(emu);

  rs = x86emu_run(emu, 0);

  if(q->reason == X86EMU_IRQ_R_RUNNING) {
    if(q->stop_requested) q->reason = X86EMU_IRQ_R_STOP;
    else if(rs) q->reason = X86EMU_IRQ_R_STOP;
    else if(emu->x86.mode & _MODE_HALTED) q->reason = X86EMU_IRQ_R_HALT;
    else q->reason = X86EMU_IRQ_R_STOP;
  }

  irq_fill_info(q, info);
  return q->reason;
}
