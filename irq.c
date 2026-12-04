/****************************************************************************
*
* Schedulable external maskable IRQ replay for libx86emu.
*
* The event queue is a per-emulator, copy-in array.  The real execution
* loop (decode.c) calls the hooks below at commit boundaries; REP string
* instructions are driven element by element so an IRQ can be delivered
* between elements with the architectural state of the partial repeat
* preserved and a restart frame pointing at the REP prefix.
*
* Default builds / emulators without an enabled queue keep using the
* untouched legacy loop path (emu->irq == NULL).
*
****************************************************************************/


#include "include/x86emu_int.h"
#include "include/irq.h"


#define IRQ_Q_INIT_CAP	8

/* Internal queue entry.  The public event is {due, vector, id}; the
 * enqueue position gives the stable tie-break for equal due values. */
struct irq_event {
  u64 due;
  u64 id;
  u32 vector;
};

struct x86emu_irq_state {
  struct irq_event *ev;
  size_t n, cap;

  u64 clock;			/* logical committed-unit count, starts at 0 */
  unsigned delivered;		/* events delivered exactly once */

  unsigned run_reason;		/* X86EMU_IRQ_R_* to return from irq_run */
  u64 budget_left;		/* committable units left in this run */
  int budget_on;

  /* Intel IA-32 interrupt window after STI (IF 0->1) or a successful
   * MOV SS / POP SS.  window_just_armed marks the establishing commit so
   * the same instruction's accounting does not consume the window. */
  unsigned window;
  unsigned window_just_armed;

  unsigned user_stop;		/* x86emu_stop() requested by caller/callback */
  unsigned hlt_seen;		/* the last halted stop was caused by HLT */
  unsigned hlt_parked;		/* HLT returned HLT_WAIT, waiting for events */

  /* Budget-suspended / active REP continuation descriptor. */
  unsigned rep_active;
  u8 rep_op;
  u8 rep_size;			/* element size: 1, 2 or 4 */
  s32 rep_inc;			/* pointer delta per element (sign via DF) */
  int rep_addr32;		/* 32-bit address size (ECX/ESI/EDI) */
  int rep_data32;		/* 32-bit operand size for word/dword ops */
  unsigned rep_cond;		/* 0: count only; 1: REPE stop-on-NZ; 2: REPNE stop-on-Z */
  int rep_src_seg;		/* source segment index (captured override) */
  u16 rep_start_cs;		/* restart frame: CS of the REP prefix */
  u32 rep_start_eip;		/* restart frame: EIP of the REP prefix */
  unsigned rep_iter;		/* current loop iteration runs the REP engine */

  u64 last_id;
  unsigned last_vec;
};


/*--------------------------- queue management ---------------------------*/

static int irq_add_entry(x86emu_t *emu, u64 due, unsigned vector, u64 id)
{
  struct x86emu_irq_state *q = emu->irq;
  size_t new_cap;
  struct irq_event *new_ev;
  size_t i;

  if(!q) {
    if(x86emu_irq_enable(emu) != X86EMU_IRQ_OK) return X86EMU_IRQ_ENOMEM;
    q = emu->irq;
  }

  if(vector > 0xff) return X86EMU_IRQ_EINVAL;

  for(i = 0; i < q->n; i++) {
    if(q->ev[i].id == id) return X86EMU_IRQ_DUP_ID;
  }

  if(q->n == q->cap) {
    new_cap = q->cap ? q->cap * 2 : IRQ_Q_INIT_CAP;
    new_ev = realloc(q->ev, new_cap * sizeof *new_ev);
    if(!new_ev) return X86EMU_IRQ_ENOMEM;	/* old queue intact */
    q->ev = new_ev;
    q->cap = new_cap;
  }

  q->ev[q->n].due = due;
  q->ev[q->n].id = id;
  q->ev[q->n].vector = vector;
  q->n++;

  return X86EMU_IRQ_OK;
}


API_SYM int x86emu_irq_enable(x86emu_t *emu)
{
  struct x86emu_irq_state *q;

  if(!emu) return X86EMU_IRQ_EINVAL;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_UNSUPPORTED;

  if(!emu->irq) {
    q = calloc(1, sizeof *q);
    if(!q) return X86EMU_IRQ_ENOMEM;
    emu->irq = q;
  }

  return X86EMU_IRQ_OK;
}


API_SYM int x86emu_irq_queue_add(x86emu_t *emu, const x86emu_irq_event_t *event)
{
  if(!emu || !event) return X86EMU_IRQ_EINVAL;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_UNSUPPORTED;

  return irq_add_entry(emu, event->due, event->vector, event->id);
}


API_SYM int x86emu_irq_add(x86emu_t *emu, u64 due, unsigned vector, u64 id)
{
  if(!emu) return X86EMU_IRQ_EINVAL;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_UNSUPPORTED;

  return irq_add_entry(emu, due, vector, id);
}


API_SYM u64 x86emu_irq_clock(const x86emu_t *emu)
{
  return emu && emu->irq ? emu->irq->clock : 0;
}


API_SYM unsigned x86emu_irq_queued(const x86emu_t *emu)
{
  return emu && emu->irq ? (unsigned) emu->irq->n : 0;
}


API_SYM unsigned x86emu_irq_delivered(const x86emu_t *emu)
{
  return emu && emu->irq ? emu->irq->delivered : 0;
}


API_SYM u64 x86emu_irq_last_id(const x86emu_t *emu)
{
  return emu && emu->irq ? emu->irq->last_id : 0;
}


API_SYM unsigned x86emu_irq_last_vector(const x86emu_t *emu)
{
  return emu && emu->irq ? emu->irq->last_vec : 0;
}


API_SYM unsigned x86emu_irq_last_reason(const x86emu_t *emu)
{
  return emu && emu->irq ? emu->irq->run_reason : 0;
}


void x86emu_irq_reset(x86emu_t *emu)
{
  struct x86emu_irq_state *q;

  if(!emu || !emu->irq) return;

  q = emu->irq;
  free(q->ev);
  memset(q, 0, sizeof *q);
  /* the queue object itself stays allocated and usable */
}


void x86emu_irq_free(struct x86emu_irq_state *q)
{
  if(q) {
    free(q->ev);
    free(q);
  }
}


struct x86emu_irq_state *x86emu_irq_clone(const struct x86emu_irq_state *src)
{
  struct x86emu_irq_state *dst;

  if(!src) return NULL;

  dst = calloc(1, sizeof *dst);
  if(!dst) return NULL;

  *dst = *src;
  dst->ev = NULL;
  dst->cap = 0;
  if(src->n) {
    dst->ev = malloc(src->n * sizeof *dst->ev);
    if(!dst->ev) {
      free(dst);
      return NULL;
    }
    memcpy(dst->ev, src->ev, src->n * sizeof *dst->ev);
    dst->cap = src->n;
  }

  /* Per-run execution state must not be shared/leaked into the clone. */
  dst->budget_on = 0;
  dst->budget_left = 0;
  dst->run_reason = 0;
  dst->rep_iter = 0;

  return dst;
}


/*--------------------------- run entry point ----------------------------*/

API_SYM unsigned x86emu_irq_run(x86emu_t *emu, u64 budget)
{
  struct x86emu_irq_state *q;
  unsigned rs;

  if(!emu) return X86EMU_IRQ_R_ERROR;
  if(MODE_PROTECTED(emu)) return X86EMU_IRQ_R_UNSUPPORTED;
  if(!emu->irq) return X86EMU_IRQ_R_UNSUPPORTED;

  q = emu->irq;

  /* Each run gets its own budget cap; clock and queue persist. */
  q->run_reason = 0;
  q->budget_left = budget;
  q->budget_on = 1;
  q->rep_iter = 0;
  q->user_stop = 0;	/* x86emu_stop is a per-run request */

  rs = x86emu_run_loop(emu, 0);

  if(q->run_reason) return q->run_reason;
  if(q->user_stop) return X86EMU_IRQ_R_STOP;
  if(rs) return X86EMU_IRQ_R_ERROR;

  /* The loop ended on _MODE_HALTED; the HLT boundary hook normally
   * records HLT_WAIT.  Keep a safe fallback. */
  return X86EMU_IRQ_R_HLT_WAIT;
}


/*--------------------------- commit accounting --------------------------*/

/* Account one committed unit.  Returns nonzero if the per-run budget is
 * now exhausted. */
static int irq_commit_unit(struct x86emu_irq_state *q)
{
  q->clock++;

  if(q->budget_on && q->budget_left) q->budget_left--;

  /* Window consumption: the instruction that established the window
   * (STI 0->1 / MOV SS / POP SS) keeps it armed for the next unit;
   * the next committed unit consumes it.  For a REP the first element
   * is that consuming boundary. */
  if(q->window_just_armed) {
    q->window_just_armed = 0;
  }
  else if(q->window) {
    q->window = 0;
  }

  return q->budget_on && q->budget_left == 0;
}


void x86emu_irq_after_op(x86emu_t *emu, u8 op1)
{
  struct x86emu_irq_state *q = emu->irq;

  (void) op1;

  if(!q) return;
  if(q->run_reason) return;	/* e.g. SS-chain rejection already recorded */
  if(q->rep_iter) {
    /* REP element accounting was done by the REP engine. */
    q->rep_iter = 0;
    return;
  }

  if(irq_commit_unit(q)) q->run_reason = X86EMU_IRQ_R_BUDGET;
}


/*--------------------------- event selection/delivery -------------------*/

/* Pick the earliest deliverable event: smallest due, with enqueue order
 * breaking ties (strict '<' keeps the lowest array index).  When
 * future_only is false only events with due <= clock are considered. */
static int irq_pick_event(struct x86emu_irq_state *q, u64 clock, int any_due)
{
  int best = -1;
  size_t i;

  for(i = 0; i < q->n; i++) {
    if(!any_due && q->ev[i].due > clock) continue;
    if(best < 0 || q->ev[i].due < q->ev[best].due) best = (int) i;
  }

  return best;
}


static void irq_remove_at(struct x86emu_irq_state *q, int idx)
{
  if((size_t) idx + 1 < q->n) {
    memmove(q->ev + idx, q->ev + idx + 1, (q->n - (size_t) idx - 1) * sizeof *q->ev);
  }
  q->n--;
}


static void irq_deliver(x86emu_t *emu, int idx, u16 ret_cs, u32 ret_eip)
{
  struct x86emu_irq_state *q = emu->irq;
  struct irq_event ev = q->ev[idx];

  irq_remove_at(q, idx);

  q->delivered++;
  q->last_id = ev.id;
  q->last_vec = ev.vector;

  /* Real IVT lookup, stack frame and IRET-compatible state switch. */
  x86emu_irq_dispatch(emu, (u8) ev.vector, ret_cs, ret_eip);
}


/* Top-of-iteration boundary poll for ordinary instruction boundaries and
 * cross-run continuation.  Returns 1 when an event was delivered. */
static int irq_poll_boundary(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;
  int idx;

  idx = irq_pick_event(q, q->clock, 0);
  if(idx < 0) return 0;

  /* IF=0: leave the event pending; never drop it or force IF. */
  if(!(emu->x86.R_FLG & FB_IF)) return 0;

  /* STI/SS window still inhibiting delivery until the next commit. */
  if(q->window) return 0;

  if(q->rep_active) {
    /* Budget-suspended REP: the frame must restart at the REP prefix. */
    irq_deliver(emu, idx, q->rep_start_cs, q->rep_start_eip);
  }
  else {
    /* Ordinary boundary: the committed instruction is complete and
     * R_EIP already points at the following instruction. */
    irq_deliver(emu, idx, emu->x86.R_CS, emu->x86.R_EIP);
  }

  return 1;
}


/*--------------------------- HLT wake -----------------------------------*/

static int irq_hlt_try_wake(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;
  int idx;

  if(!(emu->x86.R_FLG & FB_IF)) return 0;
  if(q->n == 0) return 0;

  /* HLT may sleep until the next scheduled event; advance the logical
   * count to its due (a simulation time jump, not committed units). */
  idx = irq_pick_event(q, q->clock, 1);
  if(idx < 0) return 0;

  if(q->ev[idx].due > q->clock) q->clock = q->ev[idx].due;

  emu->x86.mode &= ~_MODE_HALTED;
  q->hlt_seen = 0;
  q->hlt_parked = 0;

  /* Resume after the HLT instruction (R_EIP points past it). */
  irq_deliver(emu, idx, emu->x86.R_CS, emu->x86.R_EIP);

  return 1;
}


void x86emu_irq_hlt_note(x86emu_t *emu)
{
  if(emu->irq) emu->irq->hlt_seen = 1;
}


int x86emu_irq_hlt_boundary(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return 0;
  if(q->run_reason) return 0;	/* budget / SS rejection has priority */

  /* Explicit x86emu_stop() always wins; events never auto-wake it. */
  if(q->user_stop) {
    q->run_reason = X86EMU_IRQ_R_STOP;
    return 0;
  }

  if(!q->hlt_seen) return 0;	/* HALTED came from another path */

  if(irq_hlt_try_wake(emu)) return 1;	/* woke; loop continues in handler */

  q->hlt_parked = 1;
  q->run_reason = X86EMU_IRQ_R_HLT_WAIT;
  return 0;
}


void x86emu_irq_user_stop(x86emu_t *emu)
{
  if(emu->irq) emu->irq->user_stop = 1;
}


int x86emu_irq_stop_requested(x86emu_t *emu)
{
  return emu->irq && emu->irq->run_reason != 0;
}


/*--------------------------- STI / SS windows ---------------------------*/

void x86emu_irq_sti_armed(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return;
  /* Called only when IF actually transitioned 0 -> 1.  An STI with IF
   * already set opens no new window (STI; STI must not defer the IRQ
   * past the third instruction). */
  q->window = 1;
  q->window_just_armed = 1;
}


int x86emu_irq_ss_reject(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return 0;

  /* A still-open STI/SS window meeting another MOV SS / POP SS is the
   * uncommitted chained-SS case.  Reject before the instruction's side
   * effects instead of silently extending the window. */
  if(q->window) {
    q->run_reason = X86EMU_IRQ_R_SS_CHAIN;
    return 1;
  }

  return 0;
}


void x86emu_irq_ss_armed(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return;
  q->window = 1;
  q->window_just_armed = 1;
}


/*--------------------------- REP element engine -------------------------*/

static u32 irq_rep_count(x86emu_t *emu, const struct x86emu_irq_state *q)
{
  return q->rep_addr32 ? emu->x86.R_ECX : emu->x86.R_CX;
}


static void irq_rep_dec_count(x86emu_t *emu, const struct x86emu_irq_state *q)
{
  if(q->rep_addr32) emu->x86.R_ECX--;
  else emu->x86.R_CX--;
}


static void irq_rep_advance(x86emu_t *emu, const struct x86emu_irq_state *q)
{
  if(q->rep_addr32) {
    emu->x86.R_ESI += q->rep_inc;
    emu->x86.R_EDI += q->rep_inc;
  }
  else {
    emu->x86.R_SI += q->rep_inc;
    emu->x86.R_DI += q->rep_inc;
  }
}


/* Execute exactly one REP element with the same segment, size, direction
 * and flag semantics as the legacy inline loops in ops.c. */
static void irq_rep_element(x86emu_t *emu, struct x86emu_irq_state *q)
{
  u32 src_ofs = q->rep_addr32 ? emu->x86.R_ESI : emu->x86.R_SI;
  u32 dst_ofs = q->rep_addr32 ? emu->x86.R_EDI : emu->x86.R_DI;
  sel_t *src_seg = emu->x86.seg + q->rep_src_seg;
  sel_t *es_seg = emu->x86.seg + R_ES_INDEX;

  switch(q->rep_op) {
  case 0xa4:	/* MOVSB */
    {
      u8 val = fetch_data_byte_abs(emu, src_seg, src_ofs);
      store_data_byte_abs(emu, es_seg, dst_ofs, val);
      irq_rep_advance(emu, q);
      irq_rep_dec_count(emu, q);
    }
    break;

  case 0xa5:	/* MOVSW / MOVSD */
    if(q->rep_data32) {
      u32 val = fetch_data_long_abs(emu, src_seg, src_ofs);
      store_data_long_abs(emu, es_seg, dst_ofs, val);
    }
    else {
      u16 val = fetch_data_word_abs(emu, src_seg, src_ofs);
      store_data_word_abs(emu, es_seg, dst_ofs, val);
    }
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xa6:	/* CMPSB */
    {
      u8 v1 = fetch_data_byte_abs(emu, src_seg, src_ofs);
      u8 v2 = fetch_data_byte_abs(emu, es_seg, dst_ofs);
      cmp_byte(emu, v1, v2);
      irq_rep_advance(emu, q);
      irq_rep_dec_count(emu, q);
    }
    break;

  case 0xa7:	/* CMPSW / CMPSD */
    if(q->rep_data32) {
      u32 v1 = fetch_data_long_abs(emu, src_seg, src_ofs);
      u32 v2 = fetch_data_long_abs(emu, es_seg, dst_ofs);
      cmp_long(emu, v1, v2);
    }
    else {
      u16 v1 = fetch_data_word_abs(emu, src_seg, src_ofs);
      u16 v2 = fetch_data_word_abs(emu, es_seg, dst_ofs);
      cmp_word(emu, v1, v2);
    }
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xaa:	/* STOSB */
    store_data_byte_abs(emu, es_seg, dst_ofs, emu->x86.R_AL);
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xab:	/* STOSW / STOSD */
    if(q->rep_data32) {
      store_data_long_abs(emu, es_seg, dst_ofs, emu->x86.R_EAX);
    }
    else {
      store_data_word_abs(emu, es_seg, dst_ofs, (u16) emu->x86.R_EAX);
    }
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xac:	/* LODSB */
    emu->x86.R_AL = (u8) fetch_data_byte_abs(emu, src_seg, src_ofs);
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xad:	/* LODSW / LODSD */
    if(q->rep_data32) {
      emu->x86.R_EAX = fetch_data_long_abs(emu, src_seg, src_ofs);
    }
    else {
      emu->x86.R_AX = (u16) fetch_data_word_abs(emu, src_seg, src_ofs);
    }
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  case 0xae:	/* SCASB */
    {
      u8 val = fetch_data_byte_abs(emu, es_seg, dst_ofs);
      cmp_byte(emu, emu->x86.R_AL, val);
      irq_rep_advance(emu, q);
      irq_rep_dec_count(emu, q);
    }
    break;

  case 0xaf:	/* SCASW / SCASD */
    if(q->rep_data32) {
      u32 val = fetch_data_long_abs(emu, es_seg, dst_ofs);
      cmp_long(emu, emu->x86.R_EAX, val);
    }
    else {
      u16 val = fetch_data_word_abs(emu, es_seg, dst_ofs);
      cmp_word(emu, emu->x86.R_AX, val);
    }
    irq_rep_advance(emu, q);
    irq_rep_dec_count(emu, q);
    break;

  default:
    /* Unknown REP opcode: nothing to do. */
    q->rep_active = 0;
    break;
  }
}


/* Run REP elements until the repeat finishes, the budget runs out, or an
 * allowed IRQ is delivered at an element boundary.  Shared by the initial
 * opcode dispatch and the cross-run resume path. */
static void irq_rep_run_elements(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  for(;;) {
    int budget_done;
    int terminated = 0;
    int idx;

    if(irq_rep_count(emu, q) == 0) {
      /* Zero-count REP: a single no-op commit unit that also consumes
       * a pending STI/SS window. */
      budget_done = irq_commit_unit(q);
      q->rep_active = 0;
      if(budget_done) q->run_reason = X86EMU_IRQ_R_BUDGET;
      return;
    }

    irq_rep_element(emu, q);

    /* Each completed element is one logical commit unit. */
    budget_done = irq_commit_unit(q);

    /* REPE/REPNE termination uses the flags produced by the compare.
     * cond encoding matches eval_condition(): 4 -> Z, 5 -> NZ. */
    if((q->rep_op == 0xa6 || q->rep_op == 0xa7 ||
        q->rep_op == 0xae || q->rep_op == 0xaf) && q->rep_cond) {
      unsigned cond = q->rep_cond == 1 ? 5u : 4u;
      if(eval_condition(emu, cond)) terminated = 1;
    }

    if(irq_rep_count(emu, q) == 0) terminated = 1;

    if(terminated) {
      /* Repeat ended by count or condition: the return address for any
       * later IRQ is the instruction following the REP. */
      q->rep_active = 0;
      if(budget_done) q->run_reason = X86EMU_IRQ_R_BUDGET;
      return;
    }

    if(budget_done) {
      /* Pause with the partial REP state preserved for the next run. */
      q->rep_active = 1;
      q->run_reason = X86EMU_IRQ_R_BUDGET;
      return;
    }

    /* Element boundary: deliver a due IRQ only when IF allows and the
     * interrupt window has been consumed (the first element of a REP
     * following STI/MOV SS/POP SS is that boundary).  Existing pending
     * faults/soft interrupts keep precedence. */
    if(emu->x86.intr_type == 0 &&
       (emu->x86.R_FLG & FB_IF) && q->window == 0) {
      idx = irq_pick_event(q, q->clock, 0);
      if(idx >= 0) {
        struct irq_event ev = q->ev[idx];

        irq_remove_at(q, idx);
        q->delivered++;
        q->last_id = ev.id;
        q->last_vec = ev.vector;

        /* Push a restart frame pointing at the REP prefix; IRET later
         * re-executes the whole REP with the remaining count. */
        q->rep_active = 0;
        x86emu_irq_dispatch(emu, (u8) ev.vector,
                            q->rep_start_cs, q->rep_start_eip);
        return;
      }
    }
  }
}


int x86emu_irq_rep_dispatch(x86emu_t *emu, u8 op)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return 0;

  q->rep_active = 1;
  q->rep_iter = 1;
  q->rep_op = (u8) op;
  q->rep_addr32 = (emu->x86.mode & _MODE_ADDR32) != 0;
  q->rep_data32 = (emu->x86.mode & _MODE_DATA32) != 0;

  switch(op) {
  case 0xa4: case 0xa6: case 0xaa: case 0xac: case 0xae:
    q->rep_size = 1;
    break;
  default:
    q->rep_size = q->rep_data32 ? 4 : 2;
    break;
  }

  q->rep_inc = ACCESS_FLAG(F_DF) ? -(s32) q->rep_size : (s32) q->rep_size;
  q->rep_cond = (emu->x86.mode & _MODE_REPE) ? 1 :
                (emu->x86.mode & _MODE_REPNE) ? 2 : 0;

  /* Capture the source segment chosen by a segment override prefix;
   * the resume path runs at a fresh loop top where default_seg is
   * cleared.  Without an override string sources use DS. */
  q->rep_src_seg = emu->x86.default_seg
    ? (int) (emu->x86.default_seg - emu->x86.seg)
    : R_DS_INDEX;

  /* The loop saved CS:EIP before decoding any prefix, i.e. the REP
   * prefix itself. */
  q->rep_start_cs = emu->x86.saved_cs;
  q->rep_start_eip = emu->x86.saved_eip;

  irq_rep_run_elements(emu);

  return 1;
}


/*--------------------------- loop top action -----------------------------*/

int x86emu_irq_top(x86emu_t *emu)
{
  struct x86emu_irq_state *q = emu->irq;

  if(!q) return IRQ_TOP_DECODE;

  /* A previous HLT returned HLT_WAIT; a fresh run may have added
   * events or otherwise changed the wake condition. */
  if(q->hlt_parked) {
    if(irq_hlt_try_wake(emu)) return IRQ_TOP_DECODE;
    q->run_reason = X86EMU_IRQ_R_HLT_WAIT;
    return IRQ_TOP_BREAK;
  }

  /* Boundary poll before starting the next commit unit. */
  if(irq_poll_boundary(emu)) {
    /* If this was a budget-suspended REP, the delivery frame already
     * points at the REP prefix; the continuation descriptor is abandoned
     * because IRET restarts the REP from its beginning. */
    q->rep_active = 0;
    return IRQ_TOP_DECODE;
  }

  /* Resume a REP paused by budget exhaustion.  The engine runs until
   * the next boundary and the loop jumps to its common tail. */
  if(q->rep_active) {
    irq_rep_run_elements(emu);
    return IRQ_TOP_TAIL;
  }

  /* A run started with budget 0 must not commit any unit. */
  if(q->budget_on && q->budget_left == 0) {
    q->run_reason = X86EMU_IRQ_R_BUDGET;
    return IRQ_TOP_BREAK;
  }

  return IRQ_TOP_DECODE;
}
