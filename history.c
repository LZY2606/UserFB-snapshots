/****************************************************************************
*
* Realmode X86 Emulator Library
*
* Copyright (c) 2007-2017 SUSE LINUX GmbH; Author: Steffen Winterfeldt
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
*  THE AUTHORS DISCLAIMS ALL WARRANTIES WITH REGARD TO THIS SOFTWARE,
*  INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS, IN NO
*  EVENT SHALL THE AUTHORS BE LIABLE FOR ANY SPECIAL, INDIRECT OR
*  CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF
*  USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR
*  OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
*  PERFORMANCE OF THIS SOFTWARE.
*
*  ========================================================================
*
* Description:
*   Reversible debugging history.
*
*   The history records *changes* made by a single instruction: a fixed
*   size snapshot of the cpu state plus per-byte before-images of the
*   emulator memory (data and attribute) at exactly the touched offsets.
*   Sparse pages materialized by the step are remembered so they can be
*   returned to their unmaterialized state.  No page is ever cloned: undo
*   writes into whatever storage the page entry pointed at when the change
*   was recorded, so an externally mapped page is restored in place.
*
****************************************************************************/

#include "include/x86emu_int.h"

/* one per-byte before-image of a data and/or attribute byte */
typedef struct {
  mem2_page_t *page;		/* owning page entry */
  unsigned idx;			/* byte offset inside the page */
  unsigned char data;		/* data byte before the change */
  unsigned char attr;		/* attribute byte before the change */
  unsigned char has_data:1;
  unsigned char has_attr:1;
} hist_byte_t;

/* a page entry that did not exist before the step */
typedef struct {
  mem2_page_t *page;
} hist_page_t;

/* fixed-size cpu-state before-image */
typedef struct {
  x86emu_regs_t x86;
  u64 tsc;			/* logical timestamp counter (msr[0x10]) */
} hist_state_t;

/* one recorded instruction */
typedef struct {
  hist_state_t state;
  hist_byte_t *changes;
  unsigned nchanges, changes_cap;
  hist_page_t *created;
  unsigned ncreated, created_cap;
  unsigned mem_invalid;		/* x86emu_mem_t::invalid before the step */
} hist_entry_t;

typedef struct {
  unsigned long data_bytes;
  unsigned long attr_bytes;
  unsigned long page_creates;
  unsigned long records;
  unsigned long steps_ok;
  unsigned long steps_hlt;
  unsigned long steps_perm;
  unsigned long steps_barrier;
} hist_stats_t;

typedef struct {
  x86emu_t *emu;

  hist_entry_t *entries;	/* committed, undoable steps */
  unsigned nentries, entries_cap;

  hist_entry_t cur;		/* step currently being recorded */

  unsigned armed:1;		/* log changes into cur */
  unsigned failed:1;		/* permission failure seen in this step */
  unsigned barrier:1;		/* external side effect seen in this step */
  unsigned stepping:1;		/* a step call is in progress */
  unsigned dead:1;		/* invalidated while stepping */

  hist_stats_t stats;
} hist_t;

static void hist_entry_clear(hist_entry_t *e)
{
  free(e->changes);
  free(e->created);
  memset(e, 0, sizeof *e);
}

static int hist_reserve(hist_byte_t **buf, unsigned *cap, unsigned need)
{
  hist_byte_t *p;
  unsigned n;

  if(*cap >= need) return 0;

  n = *cap ? 2 * *cap : 16;
  while(n < need) n *= 2;

  p = realloc(*buf, n * sizeof *p);
  if(!p) return -1;

  *buf = p;
  *cap = n;

  return 0;
}

static int hist_reserve_pages(hist_page_t **buf, unsigned *cap, unsigned need)
{
  hist_page_t *p;
  unsigned n;

  if(*cap >= need) return 0;

  n = *cap ? 2 * *cap : 16;
  while(n < need) n *= 2;

  p = realloc(*buf, n * sizeof *p);
  if(!p) return -1;

  *buf = p;
  *cap = n;

  return 0;
}

static hist_t *hist_of(x86emu_mem_t *mem)
{
  return mem ? (hist_t *) mem->hist : NULL;
}

/*
 * Log a change to one byte.  Must be called *before* the primitive mutates
 * the byte, so the stored data/attr values are the instruction's before
 * image.
 */
static void hist_note(hist_t *h, mem2_page_t *page, unsigned idx, int with_data)
{
  hist_byte_t *c;

  if(!h || !h->armed || !page || !page->attr) return;

  /* bytes touching the next page must be recorded against that page */
  if(idx >= X86EMU_PAGE_SIZE) return;

  if(hist_reserve(&h->cur.changes, &h->cur.changes_cap, h->cur.nchanges + 1)) return;

  c = h->cur.changes + h->cur.nchanges++;

  c->page = page;
  c->idx = idx;
  c->attr = page->attr[idx];
  c->has_attr = 1;

  if(with_data) {
    c->data = page->data[idx];
    c->has_data = 1;
  }
  else {
    c->data = 0;
    c->has_data = 0;
  }
}

void x86emu_history_note_data(x86emu_mem_t *mem, mem2_page_t *page, unsigned idx)
{
  hist_note(hist_of(mem), page, idx, 1);
}

void x86emu_history_note_attr(x86emu_mem_t *mem, mem2_page_t *page, unsigned idx)
{
  hist_note(hist_of(mem), page, idx, 0);
}

/* a page entry was materialized during this step */
void x86emu_history_page_created(x86emu_mem_t *mem, mem2_page_t *page)
{
  hist_t *h = hist_of(mem);

  if(!h || !h->armed) return;

  if(hist_reserve_pages(&h->cur.created, &h->cur.created_cap, h->cur.ncreated + 1)) return;

  h->cur.created[h->cur.ncreated++].page = page;
}

/* a permission failure was seen during this step */
void x86emu_history_perm_fail(x86emu_mem_t *mem)
{
  hist_t *h = hist_of(mem);

  if(h && h->armed) h->failed = 1;
}

int x86emu_history_mem_armed(x86emu_mem_t *mem)
{
  hist_t *h = hist_of(mem);

  return h && h->armed;
}

int x86emu_history_armed(x86emu_t *emu)
{
  return emu && emu->mem && x86emu_history_mem_armed(emu->mem);
}

/*
 * Return 1 if the currently decoded opcode (op1 already fetched, EIP points
 * at the next byte) would observe or change the host.  Must not have any
 * emulator or host side effect beyond a read-only memory peek.
 */
void x86emu_history_hit_barrier(x86emu_t *emu)
{
  hist_t *h = hist_of(emu->mem);

  if(h && h->armed) h->barrier = 1;
}

int x86emu_history_barrier(x86emu_t *emu, u8 op1)
{
  static const unsigned char io_op[] = {
    0xe4, 0xe5, 0xe6, 0xe7,	/* in/out imm */
    0xec, 0xed, 0xee, 0xef,	/* in/out dx */
    0x6c, 0x6d, 0x6e, 0x6f,	/* ins/outs */
    0xcc, 0xcd, 0xce, 0xcf	/* int3/int/into/iret */
  };
  static const unsigned char two_byte_barrier[] = {
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35,	/* wrmsr/rdtsc/rdmsr/rdpmc/sysenter/sysexit */
    0xa2				/* cpuid */
  };
  u8 op2;
  unsigned u;

  if(!x86emu_history_armed(emu)) return 0;

  if(emu->x86.intr_type) {
    /* a pending external interrupt would call the host handler */
    x86emu_history_hit_barrier(emu);
    return 1;
  }

  for(u = 0; u < sizeof io_op; u++) {
    if(io_op[u] == op1) {
      x86emu_history_hit_barrier(emu);
      return 1;
    }
  }

  if(op1 == 0x0f) {
    op2 = vm_peek_byte(emu->mem, emu->x86.R_CS_BASE + emu->x86.R_EIP);

    for(u = 0; u < sizeof two_byte_barrier; u++) {
      if(two_byte_barrier[u] == op2) {
        x86emu_history_hit_barrier(emu);
        return 1;
      }
    }
  }

  return 0;
}

/*
 * Undo the changes recorded in e: first the per-byte before-images (in
 * reverse order, so repeated writes to the same storage end at the true
 * pre-instruction value), then the page materializations.  Undo writes
 * directly into page->attr/page->data so no access record is produced.
 * The cpu state is restored last, by the caller (or before a re-execute
 * branch).
 */
static void hist_undo(hist_entry_t *e, unsigned char def_attr)
{
  hist_byte_t *c;
  hist_page_t *pc;
  unsigned u;

  for(u = e->nchanges; u-- > 0; ) {
    c = e->changes + u;
    if(!c->page) continue;
    if(c->has_data && c->page->data) c->page->data[c->idx] = c->data;
    if(c->has_attr && c->page->attr) c->page->attr[c->idx] = c->attr;
  }

  for(u = e->ncreated; u-- > 0; ) {
    pc = e->created + u;
    if(!pc->page) continue;
    /*
     * A page that did not exist before the step is returned to its sparse
     * state.  The attr/data buffers were allocated inside vm_get_page and
     * are still owned by the page entry, so free them here.
     */
    free(pc->page->attr);
    pc->page->attr = NULL;
    pc->page->data = NULL;
    pc->page->def_attr = def_attr;
  }
}

static void hist_commit(hist_t *h)
{
  hist_entry_t *e;
  unsigned u;

  if(h->nentries >= h->entries_cap) {
    unsigned n = h->entries_cap ? 2 * h->entries_cap : 16;
    hist_entry_t *p = realloc(h->entries, n * sizeof *p);
    if(!p) {
      /* cannot keep the step: drop everything, history is invalidated */
      hist_entry_clear(&h->cur);
      h->dead = 1;
      return;
    }
    h->entries = p;
    h->entries_cap = n;
  }

  e = h->entries + h->nentries++;
  *e = h->cur;
  memset(&h->cur, 0, sizeof h->cur);

  for(u = 0; u < e->nchanges; u++) {
    if(e->changes[u].has_data) h->stats.data_bytes++;
    if(e->changes[u].has_attr) h->stats.attr_bytes++;
  }
  h->stats.page_creates += e->ncreated;
  h->stats.records += e->nchanges;
}

static void hist_discard_entries(hist_t *h)
{
  unsigned u;

  for(u = 0; u < h->nentries; u++) hist_entry_clear(h->entries + u);
  h->nentries = 0;
}

static void hist_free(hist_t *h)
{
  if(!h) return;

  hist_discard_entries(h);
  free(h->entries);
  hist_entry_clear(&h->cur);
  free(h);
}

API_SYM int x86emu_history_enable(x86emu_t *emu)
{
  hist_t *h;

  if(!emu || !emu->mem) return X86EMU_HISTORY_ENABLE_EMU;
  if(emu->mem->hist) return X86EMU_HISTORY_ENABLE_ACTIVE;

  if(emu->memio != vm_memio || emu->code_check) return X86EMU_HISTORY_ENABLE_HANDLER;

  h = calloc(1, sizeof *h);
  if(!h) return X86EMU_HISTORY_ENABLE_NOMEM;

  h->emu = emu;
  emu->mem->hist = h;

  return X86EMU_HISTORY_ENABLE_OK;
}

API_SYM int x86emu_history_disable(x86emu_t *emu)
{
  if(!emu || !emu->mem) return X86EMU_HISTORY_INACTIVE;
  if(!emu->mem->hist) return X86EMU_HISTORY_INACTIVE;

  hist_free((hist_t *) emu->mem->hist);
  emu->mem->hist = NULL;

  return X86EMU_HISTORY_OK;
}

/*
 * Called from every entry point that changes mappings, permissions,
 * handlers, resets state or runs the emulator normally.  It makes the
 * recorded history unusable (there would be no correct before-image any
 * more) and releases its records.  History mode itself stays enabled.
 */
API_SYM void x86emu_history_invalidate(x86emu_t *emu)
{
  hist_t *h;

  if(!emu || !emu->mem || !(h = hist_of(emu->mem))) return;

  hist_discard_entries(h);
  hist_entry_clear(&h->cur);
  memset(&h->stats, 0, sizeof h->stats);

  if(h->stepping) h->dead = 1;
}

/* the caller is shutting down the object */
void x86emu_history_free(x86emu_t *emu)
{
  hist_t *h;

  if(!emu || !emu->mem || !(h = hist_of(emu->mem))) return;

  emu->mem->hist = NULL;
  hist_free(h);
}

/*
 * Execute exactly one instruction as one history transaction.
 */
API_SYM int x86emu_history_step(x86emu_t *emu)
{
  hist_t *h;
  int r;

  if(!emu || !emu->mem || !(h = hist_of(emu->mem))) return X86EMU_HISTORY_INACTIVE;
  if(h->stepping) return X86EMU_HISTORY_INACTIVE;

  if(h->dead) {
    hist_discard_entries(h);
    hist_entry_clear(&h->cur);
    h->dead = 0;
    return X86EMU_HISTORY_INACTIVE;
  }

  if(MODE_HALTED) return X86EMU_HISTORY_HLT;

  /* start a fresh transaction: fixed cpu state front image */
  hist_entry_clear(&h->cur);
  h->cur.state.x86 = emu->x86;
  h->cur.state.tsc = emu->x86.R_TSC;
  h->cur.mem_invalid = emu->mem->invalid;

  h->armed = 1;
  h->failed = 0;
  h->barrier = 0;
  h->stepping = 1;

  r = x86emu_exec_one(emu);

  h->armed = 0;
  h->stepping = 0;

  if(h->failed) {
    /* permission failure: undo the whole step, publish nothing */
    hist_undo(&h->cur, h->emu->mem->def_attr);
    emu->x86 = h->cur.state.x86;
    emu->x86.R_TSC = h->cur.state.tsc;
    emu->mem->invalid = h->cur.mem_invalid;
    hist_entry_clear(&h->cur);
    h->dead = 0;
    h->stats.steps_perm++;
    return X86EMU_HISTORY_PERM;
  }

  if(h->barrier || r == 2) {
    /* external side effect: nothing ran; revert anything prefix fetch did */
    hist_undo(&h->cur, h->emu->mem->def_attr);
    emu->x86 = h->cur.state.x86;
    emu->x86.R_TSC = h->cur.state.tsc;
    emu->mem->invalid = h->cur.mem_invalid;
    hist_entry_clear(&h->cur);
    h->dead = 0;
    h->stats.steps_barrier++;
    return X86EMU_HISTORY_BARRIER;
  }

  if(h->dead) {
    /* a callback invalidated the history while the step ran */
    hist_undo(&h->cur, h->emu->mem->def_attr);
    emu->x86 = h->cur.state.x86;
    emu->x86.R_TSC = h->cur.state.tsc;
    emu->mem->invalid = h->cur.mem_invalid;
    hist_entry_clear(&h->cur);
    h->dead = 0;
    return X86EMU_HISTORY_INACTIVE;
  }

  h->stats.steps_ok += r == 1 ? 0 : 1;
  h->stats.steps_hlt += r == 1 ? 1 : 0;

  hist_commit(h);

  if(h->dead) {
    /* could not retain the entry */
    hist_discard_entries(h);
    return X86EMU_HISTORY_INACTIVE;
  }

  return r == 1 ? X86EMU_HISTORY_HLT : X86EMU_HISTORY_OK;
}


/*
 * Undo the most recent recorded step.
 */
API_SYM int x86emu_history_back(x86emu_t *emu)
{
  hist_t *h;
  hist_entry_t *e;

  if(!emu || !emu->mem || !(h = hist_of(emu->mem))) return X86EMU_HISTORY_INACTIVE;
  if(h->stepping) return X86EMU_HISTORY_INACTIVE;

  if(h->dead) {
    hist_discard_entries(h);
    hist_entry_clear(&h->cur);
    h->dead = 0;
    return X86EMU_HISTORY_EMPTY;
  }

  if(!h->nentries) return X86EMU_HISTORY_EMPTY;

  e = h->entries + h->nentries - 1;

  hist_undo(e, emu->mem->def_attr);

  emu->x86 = e->state.x86;
  emu->x86.R_TSC = e->state.tsc;
  emu->mem->invalid = e->mem_invalid;

  /* the step is consumed; releasing its records frees the storage */
  {
    unsigned u;
    for(u = 0; u < e->nchanges; u++) {
      if(e->changes[u].has_data && h->stats.data_bytes) h->stats.data_bytes--;
      if(e->changes[u].has_attr && h->stats.attr_bytes) h->stats.attr_bytes--;
    }
    if(h->stats.records >= e->nchanges) h->stats.records -= e->nchanges;
    if(h->stats.page_creates >= e->ncreated) h->stats.page_creates -= e->ncreated;
  }

  hist_entry_clear(e);
  h->nentries--;

  return X86EMU_HISTORY_OK;
}

/*
 * Copy size bytes of data and attributes of the current emulator memory to
 * the caller's buffers without changing attributes, materializing pages or
 * producing access records.  Unmaterialized bytes read as 0xff data and the
 * default attribute of their page table (or the memory default).
 * Either data or attr may be NULL.
 */
API_SYM int x86emu_history_peek(x86emu_t *emu, unsigned addr, unsigned size,
                                unsigned char *data, unsigned char *attr)
{
  x86emu_mem_t *mem;
  mem2_pdir_t *pdir;
  mem2_ptable_t *ptable;
  mem2_page_t page;
  unsigned i, pdir_idx, ptable_idx, page_idx, def;

  if(!emu || !(mem = emu->mem) || !size) return X86EMU_HISTORY_INACTIVE;

  pdir = mem->pdir;

  for(i = 0; i < size; i++, addr++) {
    def = mem->def_attr;

    page.attr = NULL;
    page.data = NULL;

    pdir_idx = addr >> (32 - X86EMU_PDIR_BITS);
    ptable_idx = (addr >> X86EMU_PAGE_BITS) & ((1 << X86EMU_PTABLE_BITS) - 1);
    page_idx = addr & (X86EMU_PAGE_SIZE - 1);

    if(pdir && (ptable = (*pdir)[pdir_idx])) {
      page = (*ptable)[ptable_idx];
      def = page.def_attr;
    }

    if(data) data[i] = page.data ? page.data[page_idx] : 0xff;
    if(attr) attr[i] = page.attr ? page.attr[page_idx] : (unsigned char) def;
  }

  return X86EMU_HISTORY_OK;
}

API_SYM void x86emu_history_stats(x86emu_t *emu, x86emu_history_stats_t *stats)
{
  hist_t *h;

  if(!stats) return;

  memset(stats, 0, sizeof *stats);

  if(!emu || !emu->mem || !(h = hist_of(emu->mem))) return;

  stats->entries = h->nentries;
  stats->records = h->stats.records;
  stats->data_bytes = h->stats.data_bytes;
  stats->attr_bytes = h->stats.attr_bytes;
  stats->page_creates = h->stats.page_creates;
  stats->steps_ok = h->stats.steps_ok;
  stats->steps_hlt = h->stats.steps_hlt;
  stats->steps_perm = h->stats.steps_perm;
  stats->steps_barrier = h->stats.steps_barrier;
}
