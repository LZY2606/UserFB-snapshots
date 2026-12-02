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
*   Reversible debugging mode. Drives the existing instruction executor
*   one instruction at a time and records change records (not full clones)
*   so steps can be undone.
*
****************************************************************************/


#include "include/x86emu_int.h"

/*
 * A memory change record. Only bytes actually touched by a step get one.
 * For materialized pages both the old data byte and the old attribute
 * byte are kept; for pages that did not exist (or whose backing store was
 * remapped through x86emu_set_page) at the start of the step only the old
 * page descriptor state is needed and data/attr carry no per-byte values.
 */
typedef struct hist_mem {
  u32 addr;
  u8 old_data;
  u8 old_attr;
  u8 page_created;	/* page was not materialized before this step */
  struct hist_mem *next;
} hist_mem_t;

/*
 * One history entry = one instruction (a REP string instruction is a
 * single entry). The CPU preimage has a fixed size; memory preimages are
 * the sparse change list hanging off mem.
 */
typedef struct hist_entry {
  x86emu_regs_t regs;		/* CPU state before the instruction */
  unsigned mem_invalid;		/* mem->invalid before the instruction */
  unsigned halted;		/* _MODE_HALTED state before the instruction */
  hist_mem_t *mem;
  struct hist_entry *next;
} hist_entry_t;

typedef struct {
  hist_entry_t *head;		/* newest recorded step */
  unsigned depth;
  unsigned step_failed;		/* an access of the in-flight step failed */
  u32 fetch_addrs[32];		/* instruction bytes consumed by the probe */
  unsigned fetch_n;
  x86emu_history_stats_t stats;
} history_t;

static unsigned history_page_index(unsigned addr)
{
  return (addr >> X86EMU_PAGE_BITS) & ((1 << X86EMU_PTABLE_BITS) - 1);
}

static unsigned history_pdir_index(unsigned addr)
{
  return addr >> (32 - X86EMU_PDIR_BITS);
}

static mem2_page_t *history_find_page(x86emu_mem_t *mem, unsigned addr)
{
  mem2_pdir_t *pdir;
  mem2_ptable_t *ptable;

  if(!(pdir = mem->pdir)) return NULL;
  if(!(ptable = (*pdir)[history_pdir_index(addr)])) return NULL;

  return (*ptable) + history_page_index(addr);
}

static void history_free_mems(hist_mem_t *m)
{
  hist_mem_t *next;

  while(m) {
    next = m->next;
    free(m);
    m = next;
  }
}

static void history_free_entry(hist_entry_t *e)
{
  history_free_mems(e->mem);
  free(e->regs.msr);
  free(e->regs.msr_perm);
  free(e);
}

static void history_discard(x86emu_t *emu)
{
  history_t *h = emu->hist;
  hist_entry_t *e, *next;

  if(!h) return;

  for(e = h->head; e; e = next) {
    next = e->next;
    history_free_entry(e);
  }

  h->head = NULL;
  h->depth = 0;
}

/* Drop the whole history and its bookkeeping structure. */
static void history_destroy(x86emu_t *emu)
{
  history_t *h = emu->hist;

  if(!h) return;

  history_discard(emu);
  free(h);
  emu->hist = NULL;
}

/*
 * Record the preimage of a single byte before the current step changes
 * it. The first touch of a byte within a step wins, so repeated writes
 * (e.g. one REP hitting the same storage several times, or two guest
 * pages aliased to the same host storage) keep the true original value.
 * Restoring happens in reverse order.
 */
static hist_mem_t *history_record_byte(hist_entry_t *e, x86emu_mem_t *mem,
  unsigned addr)
{
  hist_mem_t *m;
  mem2_page_t *page;
  unsigned idx = addr & (X86EMU_PAGE_SIZE - 1);

  for(m = e->mem; m; m = m->next) {
    if(m->addr == addr) return m;
  }

  m = calloc(1, sizeof *m);
  if(!m) return NULL;

  m->addr = addr;
  page = history_find_page(mem, addr);

  if(page && page->attr) {
    m->old_data = page->data[idx];
    m->old_attr = page->attr[idx];
    m->page_created = 0;
  }
  else {
    /* page gets materialized by this step; undo will remove it again */
    m->old_data = 0xff;
    m->old_attr = page ? page->def_attr : mem->def_attr;
    m->page_created = 1;
  }

  m->next = e->mem;
  e->mem = m;

  return m;
}

/*
 * memio wrapper used while a history step runs. It sits in front of the
 * default vm_memio handler, records preimages and refuses host visible
 * port I/O with a barrier.
 */
static unsigned history_memio(x86emu_t *emu, u32 addr, u32 *val, unsigned type)
{
  history_t *h = emu->hist;
  hist_entry_t *e = h ? h->head : NULL;
  unsigned bits = type & 0xff;
  unsigned kind = type & ~0xff;
  unsigned n, i, err;

  /* The head entry is the in-flight step while it is being executed. */
  if(!e) return 1;

  switch(kind) {
    case X86EMU_MEMIO_I:
    case X86EMU_MEMIO_O:
      /* host observable; never call the real port handler */
      emu->mem->invalid = 1;
      h->step_failed = 1;
      return 1;

    case X86EMU_MEMIO_R:
    case X86EMU_MEMIO_W:
    case X86EMU_MEMIO_X:
      break;

    default:
      break;
  }

  switch(bits) {
    case X86EMU_MEMIO_8:
    case X86EMU_MEMIO_8_NOPERM:
      n = 1;
      break;
    case X86EMU_MEMIO_16:
      n = 2;
      break;
    case X86EMU_MEMIO_32:
      n = 4;
      break;
    default:
      n = 0;
      break;
  }

  for(i = 0; i < n; i++) {
    if(!history_record_byte(e, emu->mem, addr + i)) {
      emu->mem->invalid = 1;
      h->step_failed = 1;
      return 1;
    }
  }

  err = vm_memio(emu, addr, val, type);
  if(err) h->step_failed = 1;

  return err;
}

/* Barrier check run before dispatching an instruction. */
static int history_barrier_op(u8 op1, u8 op2, int two_byte)
{
  /* port I/O: in/out imm, in/out dx, ins/outs, int1/icebp */
  static const u8 io_main[] = {
    0xe4, 0xe5, 0xe6, 0xe7, 0xec, 0xed, 0xee, 0xef,
    0x6c, 0x6d, 0x6e, 0x6f, 0xf1
  };
  unsigned i;

  if(!two_byte) {
    if(op1 == 0xcc || op1 == 0xcd || op1 == 0xce) return 1;	/* interrupts */

    for(i = 0; i < sizeof io_main; i++) {
      if(op1 == io_main[i]) return 1;
    }

    return 0;
  }

  /* two byte opcodes */
  switch(op2) {
    case 0x30:	/* wrmsr */
    case 0x31:	/* rdtsc */
    case 0x32:	/* rdmsr */
    case 0x33:	/* rdpmc */
    case 0xa2:	/* cpuid */
      return 1;
  }

  return 0;
}

/*
 * Read one instruction byte without any side effects: no page is
 * materialized and no access bit is touched. Mirrors the permission logic
 * of vm_x_byte(). Returns 0 on success, -1 when the byte is not
 * executable (the real executor would flag this as a permission failure).
 */
static int history_silent_fetch(x86emu_t *emu, unsigned addr, u8 *out)
{
  mem2_page_t *page = history_find_page(emu->mem, addr);
  unsigned idx = addr & (X86EMU_PAGE_SIZE - 1);
  unsigned char attr;

  if(page && page->attr) {
    attr = page->attr[idx];
    if(!(attr & X86EMU_PERM_X)) return -1;
    *out = page->data[idx];
    return 0;
  }

  /* unmaterialized page behaves like its default attribute, data 0xff */
  attr = page ? page->def_attr : emu->mem->def_attr;
  if(!(attr & X86EMU_PERM_X)) return -1;
  *out = 0xff;

  return 0;
}

/*
 * Decode prefixes and the opcode (including the 0x0f escape) without
 * executing anything and without touching memory state, mirroring the
 * prefix loop of x86emu_run(). On return emu->x86.mode and default_seg
 * carry the prefix effects exactly as x86emu_run() would leave them and
 * EIP points past the opcode byte(s), so the matching optab entry can be
 * called directly. Returns -1 when an instruction byte is not executable.
 */
static int history_fetch_opcode(x86emu_t *emu, u8 *op1_out, u8 *op2_out,
  int *two_byte_out)
{
  history_t *h = emu->hist;
  u8 op1;

  for(;;) {
    u32 lin = emu->x86.R_CS_BASE + emu->x86.R_EIP;

    if(history_silent_fetch(emu, lin, &op1) < 0) {
      return -1;
    }
    if(h && h->fetch_n < sizeof h->fetch_addrs / sizeof h->fetch_addrs[0]) {
      h->fetch_addrs[h->fetch_n++] = lin;
    }

    if(MODE_CODE32) emu->x86.R_EIP++;
    else emu->x86.R_IP++;

    switch(op1) {
      case 0x26:
        memcpy(emu->x86.decode_seg, "es:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_ES_INDEX;
        break;
      case 0x2e:
        memcpy(emu->x86.decode_seg, "cs:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_CS_INDEX;
        break;
      case 0x36:
        memcpy(emu->x86.decode_seg, "ss:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_SS_INDEX;
        break;
      case 0x3e:
        memcpy(emu->x86.decode_seg, "ds:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_DS_INDEX;
        break;
      case 0x64:
        memcpy(emu->x86.decode_seg, "fs:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_FS_INDEX;
        break;
      case 0x65:
        memcpy(emu->x86.decode_seg, "gs:[", 4);
        emu->x86.default_seg = emu->x86.seg + R_GS_INDEX;
        break;
      case 0x66:
        emu->x86.mode ^= _MODE_DATA32;
        break;
      case 0x67:
        emu->x86.mode ^= _MODE_ADDR32;
        break;
      case 0xf0:
        OP_DECODE("lock: ");
        break;
      case 0xf2:
        OP_DECODE("repne ");
        emu->x86.mode |= _MODE_REPNE;
        break;
      case 0xf3:
        OP_DECODE("repe ");
        emu->x86.mode |= _MODE_REPE;
        break;
      default:
        *op1_out = op1;
        *two_byte_out = 0;

        if(op1 != 0x0f) return 0;

        {
          u8 op2;

          /*
           * Identify the secondary opcode for the barrier decision, but
           * leave EIP pointing at it: the two byte handler fetches op2
           * itself through the recording wrapper, exactly as it does in
           * x86emu_run(). So this byte is neither consumed here nor added
           * to the prefix fetch replay list.
           */
          if(history_silent_fetch(emu,
            emu->x86.R_CS_BASE + emu->x86.R_EIP, &op2) < 0) {
            return -1;
          }

          *op2_out = op2;
          *two_byte_out = 1;
          return 0;
        }
    }
  }
}

/*
 * Restore one memory change record. Records are walked newest to oldest;
 * repeated stores to one byte therefore end with the original value.
 * Must not go through the public write helpers, as those would create
 * fresh access records.
 */
static void history_restore_mem(x86emu_t *emu, hist_mem_t *m)
{
  x86emu_mem_t *mem = emu->mem;
  mem2_page_t *page;
  unsigned idx = m->addr & (X86EMU_PAGE_SIZE - 1);

  page = history_find_page(mem, m->addr);

  if(m->page_created) {
    /*
     * This step materialized the page (or remapped a not yet materialized
     * page through x86emu_set_page). Return it to its pre-step state.
     */
    if(page) {
      if(page->data && page->attr && page->data == page->attr + X86EMU_PAGE_SIZE) {
        /* library owned sparse page: free it again */
        free(page->attr);
        page->attr = NULL;
        page->data = NULL;
      }
      else if(page->attr) {
        /*
         * x86emu_set_page() on a previously absent page: drop the
         * library allocated attribute array and detach the external
         * mapping; it is restored in place rather than replaced by a
         * library copy.
         */
        free(page->attr);
        page->attr = NULL;
        page->data = NULL;
      }
    }
    return;
  }

  if(!page || !page->attr) return;

  page->data[idx] = m->old_data;
  page->attr[idx] = m->old_attr;
}

/* Restore CPU and memory state stored in an entry. */
static void history_apply_undo(x86emu_t *emu, hist_entry_t *e)
{
  hist_mem_t *m, *next;

  /* memory first, reverse order of recording */
  for(m = e->mem; m; m = next) {
    next = m->next;
    history_restore_mem(emu, m);
  }

  emu->mem->invalid = e->mem_invalid;

  /* CPU preimage: keep allocated MSR storage, swap the contents only */
  {
    u64 *msr = emu->x86.msr;
    unsigned char *msr_perm = emu->x86.msr_perm;

    emu->x86 = e->regs;
    emu->x86.msr = msr;
    emu->x86.msr_perm = msr_perm;
    memcpy(msr, e->regs.msr, X86EMU_MSRS * sizeof *msr);
    memcpy(msr_perm, e->regs.msr_perm, X86EMU_MSRS * sizeof *msr_perm);
  }

  if(e->halted) emu->x86.mode |= _MODE_HALTED;
  else emu->x86.mode &= ~_MODE_HALTED;
}

/* Undo the newest recorded step. */
static int history_undo(x86emu_t *emu, hist_entry_t *e)
{
  history_t *h = emu->hist;

  history_apply_undo(emu, e);

  h->head = e->next;
  h->depth--;
  history_free_entry(e);

  return 0;
}

API_SYM int x86emu_history_enable(x86emu_t *emu)
{
  history_t *h;

  if(!emu) return -1;

  /* only the built-in memory and no code check handler are supported */
  if(emu->memio != vm_memio || emu->code_check) return -1;

  if(emu->hist) history_destroy(emu);

  h = calloc(1, sizeof *h);
  if(!h) return -1;

  emu->hist = h;

  return 0;
}

API_SYM int x86emu_history_disable(x86emu_t *emu)
{
  if(!emu) return -1;
  if(!emu->hist) return -1;

  history_destroy(emu);

  return 0;
}

API_SYM int x86emu_history_step(x86emu_t *emu)
{
  history_t *h;
  hist_entry_t *e;
  x86emu_memio_handler_t real_memio;
  u64 *saved_msr;
  unsigned char *saved_msr_perm;
  unsigned saved_eip, saved_cs;
  u8 op1 = 0, op2 = 0;
  int two_byte = 0;
  int result;

  if(!emu || !(h = emu->hist)) return X86EMU_HIST_BUSY;

  h->stats.steps++;

  if(emu->x86.mode & _MODE_HALTED) {
    /* a halted CPU cannot step; back up first */
    return X86EMU_HIST_HLT;
  }

  /* Fixed size CPU preimage plus the sparse memory change list. It is
   * taken at the clean instruction boundary, before prefix decoding. */
  e = calloc(1, sizeof *e);
  if(!e) return X86EMU_HIST_BUSY;

  saved_msr = malloc(X86EMU_MSRS * sizeof *saved_msr);
  saved_msr_perm = malloc(X86EMU_MSRS * sizeof *saved_msr_perm);
  if(!saved_msr || !saved_msr_perm) {
    free(saved_msr);
    free(saved_msr_perm);
    free(e);
    return X86EMU_HIST_BUSY;
  }

  e->regs = emu->x86;
  e->regs.msr = saved_msr;
  e->regs.msr_perm = saved_msr_perm;
  memcpy(saved_msr, emu->x86.msr, X86EMU_MSRS * sizeof *saved_msr);
  memcpy(saved_msr_perm, emu->x86.msr_perm,
    X86EMU_MSRS * sizeof *saved_msr_perm);

  e->mem_invalid = emu->mem->invalid;
  e->halted = (emu->x86.mode & _MODE_HALTED) ? 1 : 0;

  saved_cs = emu->x86.R_CS;
  saved_eip = emu->x86.R_EIP;

  /* prepare instruction state exactly like x86emu_run() does */
  *(emu->x86.disasm_ptr = emu->x86.disasm_buf) = 0;
  emu->x86.instr_len = 0;
  emu->x86.mode = 0;
  if(ACC_D(emu->x86.R_CS_ACC)) {
    emu->x86.mode |= _MODE_DATA32 | _MODE_ADDR32 | _MODE_CODE32;
  }
  if(ACC_D(emu->x86.R_SS_ACC)) {
    emu->x86.mode |= _MODE_STACK32;
  }
  emu->x86.default_seg = NULL;
  memcpy(emu->x86.decode_seg, "[", 1);
  emu->x86.saved_cs = saved_cs;
  emu->x86.saved_eip = saved_eip;
  h->fetch_n = 0;

  /*
   * Walk the prefixes and opcode silently. Anything that could touch the
   * host returns a barrier before any state changes; the probe itself
   * only advances EIP and sets prefix mode bits, all covered by the
   * preimage and rolled back below.
   */
  if(history_fetch_opcode(emu, &op1, &op2, &two_byte) < 0) {
    history_apply_undo(emu, e);
    history_free_entry(e);
    h->stats.perm_fails++;
    return X86EMU_HIST_PERM;
  }

  if(history_barrier_op(op1, op2, two_byte)) {
    history_apply_undo(emu, e);
    history_free_entry(e);
    h->stats.barriers++;
    return X86EMU_HIST_BARRIER;
  }

  /* make the in-flight entry visible to the memio wrapper */
  e->next = h->head;
  h->head = e;
  h->step_failed = 0;

  real_memio = emu->memio;
  emu->memio = history_memio;

  /*
   * The silent probe did not mark the consumed prefix/opcode bytes as
   * executed. Replay those execute accesses through the recording wrapper
   * so their access attributes are tracked exactly as fetch_byte() would
   * track them in a normal run.
   */
  {
    unsigned k;

    for(k = 0; k < h->fetch_n; k++) {
      u32 fval = 0;

      if(history_memio(emu, h->fetch_addrs[k], &fval,
        X86EMU_MEMIO_X | X86EMU_MEMIO_8)) {
        emu->memio = real_memio;
        h->head = e->next;
        history_apply_undo(emu, e);
        history_free_entry(e);
        h->step_failed = 0;
        h->stats.perm_fails++;
        return X86EMU_HIST_PERM;
      }
    }
  }

  /*
   * Execute one instruction through the existing executor. Prefix mode
   * bits and EIP (already past the opcode byte(s)) are exactly what
   * x86emu_run() would present at this point.
   */
  (*x86emu_optab[op1])(emu, op1);

  /* pending software/fault interrupts are external events: barrier them */
  if(emu->x86.intr_type) {
    emu->memio = real_memio;
    h->head = e->next;
    history_apply_undo(emu, e);
    history_free_entry(e);
    h->step_failed = 0;
    h->stats.barriers++;
    return X86EMU_HIST_BARRIER;
  }

  emu->memio = real_memio;

  if(h->step_failed || emu->mem->invalid) {
    /*
     * Debug transaction semantics: a permission failure publishes
     * nothing. Roll back every byte, attribute, page materialization,
     * register and the invalid flag, then report the failure. The entry
     * was linked only to make the memio wrapper record into it; unlink
     * and free it without touching the committed depth.
     */
    h->head = e->next;
    history_apply_undo(emu, e);
    history_free_entry(e);
    h->step_failed = 0;
    h->stats.perm_fails++;
    return X86EMU_HIST_PERM;
  }

  if(emu->x86.mode & _MODE_HALTED) {
    result = X86EMU_HIST_HLT;
  }
  else {
    result = X86EMU_HIST_OK;
  }

  /* commit: the entry is already linked; update statistics */
  h->depth++;
  {
    hist_mem_t *m;
    unsigned long data_bytes = 0, attr_bytes = 0, page_events = 0;

    for(m = e->mem; m; m = m->next) {
      if(m->page_created) page_events++;
      else {
        data_bytes++;
        attr_bytes++;
      }
    }
    h->stats.data_bytes += data_bytes;
    h->stats.attr_bytes += attr_bytes;
    h->stats.page_events += page_events;
  }

  return result;
}

API_SYM int x86emu_history_back(x86emu_t *emu)
{
  history_t *h;
  hist_entry_t *e;

  if(!emu || !(h = emu->hist)) return X86EMU_HIST_BUSY;

  e = h->head;
  if(!e) return X86EMU_HIST_EMPTY;

  history_undo(emu, e);

  /*
   * Undoing releases the recorded preimages, so the retained byte counts
   * shrink again; the cumulative attempt counters stay untouched.
   */
  h->stats.data_bytes = 0;
  h->stats.attr_bytes = 0;
  h->stats.page_events = 0;
  for(e = h->head; e; e = e->next) {
    hist_mem_t *m;

    for(m = e->mem; m; m = m->next) {
      if(m->page_created) h->stats.page_events++;
      else {
        h->stats.data_bytes++;
        h->stats.attr_bytes++;
      }
    }
  }

  return X86EMU_HIST_OK;
}

API_SYM void x86emu_history_peek(x86emu_t *emu, unsigned addr, unsigned len,
  unsigned char *data, unsigned char *attr)
{
  unsigned i;

  if(!emu || !emu->mem) return;

  for(i = 0; i < len; i++) {
    unsigned a = addr + i;
    mem2_page_t *page = history_find_page(emu->mem, a);
    unsigned idx = a & (X86EMU_PAGE_SIZE - 1);

    if(page && page->attr) {
      if(data) data[i] = page->data[idx];
      if(attr) attr[i] = page->attr[idx];
    }
    else {
      /* unmaterialized byte: 0xff with the default attribute */
      if(data) data[i] = 0xff;
      if(attr) attr[i] = page ? page->def_attr : emu->mem->def_attr;
    }
  }
}

API_SYM void x86emu_history_get_stats(x86emu_t *emu,
  x86emu_history_stats_t *stats)
{
  history_t *h;

  if(!stats) return;

  memset(stats, 0, sizeof *stats);
  if(!emu || !(h = emu->hist)) return;

  stats->enabled = 1;
  stats->depth = h->depth;
  stats->data_bytes = h->stats.data_bytes;
  stats->attr_bytes = h->stats.attr_bytes;
  stats->page_events = h->stats.page_events;
  stats->steps = h->stats.steps;
  stats->perm_fails = h->stats.perm_fails;
  stats->barriers = h->stats.barriers;
}

/*
 * Called by the official mutating entry points. Any change that cannot be
 * represented in the history invalidates it; observation goes through
 * x86emu_history_peek() instead. Safe to call when history is disabled.
 */
void x86emu_history_invalidate(x86emu_t *emu)
{
  if(emu && emu->hist) history_discard(emu);
}

/* Release all history bookkeeping; used when the emulator is destroyed. */
void x86emu_history_free(x86emu_t *emu)
{
  if(emu && emu->hist) history_destroy(emu);
}
