/****************************************************************************
*
* Contract tests for the reversible debugging history.
*
* Deterministic byte-sized programs; each case checks the forward result,
* step-by-step rollback and re-execution, plus the memory bookkeeping
* (before-images, sparse pages, aliases, barriers).
*
****************************************************************************/

#include "contract.h"
#include "x86emu.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CODE_ADDR 0x100

static x86emu_t *emu_new(void)
{
  x86emu_t *emu = x86emu_new(X86EMU_PERM_RWX, 0);

  assert(emu);

  for(unsigned u = 0; u < 8; u++) x86emu_set_seg_register(emu, emu->x86.seg + u, 0);

  return emu;
}

static void load_code(x86emu_t *emu, unsigned addr, const unsigned char *code, unsigned len)
{
  for(unsigned u = 0; u < len; u++) x86emu_write_byte(emu, addr + u, code[u]);
}

static unsigned peek_data(x86emu_t *emu, unsigned addr)
{
  unsigned char d = 0x5a, a = 0;

  assert(x86emu_history_peek(emu, addr, 1, &d, &a) == X86EMU_HISTORY_OK);

  return d;
}

static unsigned peek_attr(x86emu_t *emu, unsigned addr)
{
  unsigned char d = 0, a = 0x5a;

  assert(x86emu_history_peek(emu, addr, 1, &d, &a) == X86EMU_HISTORY_OK);

  return a;
}

static void peek_range(x86emu_t *emu, unsigned addr, unsigned len,
                       unsigned char *data, unsigned char *attr)
{
  assert(x86emu_history_peek(emu, addr, len, data, attr) == X86EMU_HISTORY_OK);
}

/* materialized (attr allocated) state of the guest page containing addr */
static int page_materialized(x86emu_t *emu, unsigned addr)
{
  x86emu_mem_t *mem = emu->mem;
  mem2_pdir_t *pdir;
  mem2_ptable_t *ptable;
  unsigned pdir_idx = addr >> (32 - X86EMU_PDIR_BITS);

  if(!mem || !(pdir = mem->pdir)) return 0;
  if(!(ptable = (*pdir)[pdir_idx])) return 0;

  return (*ptable)[(addr >> X86EMU_PAGE_BITS) & ((1 << X86EMU_PTABLE_BITS) - 1)].attr != NULL;
}

/*
 * Run one step, back it, run it again, and compare the whole observable
 * state.  The state is captured with history_peek so it does not itself
 * invalidate the history.
 */
typedef struct {
  u32 eax, ecx, edx, ebx, esi, edi, ebp, esp, eip, eflags;
  u32 mem[16];
  unsigned char attr[16];
  unsigned halted;
} snap_t;

static void snapshot(x86emu_t *emu, unsigned addr, snap_t *s)
{
  memset(s, 0, sizeof *s);
  s->eax = emu->x86.R_EAX; s->ecx = emu->x86.R_ECX; s->edx = emu->x86.R_EDX;
  s->ebx = emu->x86.R_EBX; s->esi = emu->x86.R_ESI; s->edi = emu->x86.R_EDI;
  s->ebp = emu->x86.R_EBP; s->esp = emu->x86.R_ESP; s->eip = emu->x86.R_EIP;
  s->eflags = emu->x86.R_EFLG;
  s->halted = (emu->x86.mode & 0x80) != 0;

  assert(x86emu_history_peek(emu, addr, 16, NULL, s->attr) == X86EMU_HISTORY_OK);

  for(unsigned u = 0; u < 16; u++) s->mem[u] = peek_data(emu, addr + u);
}

static void same_state(const snap_t *a, const snap_t *b)
{
  assert(!memcmp(a, b, sizeof *a));
}

/*
 * instructions group
 */
static void ins_arith16(void)
{
  static const unsigned char code[] = {
    0xb8, 0x34, 0x12,			/* mov ax,0x1234 */
    0x05, 0x10, 0x00,			/* add ax,0x10 */
    0xa3, 0x00, 0x02			/* mov [0x200],ax */
  };
  x86emu_t *emu = emu_new();
  unsigned char d0, a0;
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  peek_range(emu, 0x200, 1, &d0, &a0);

  snapshot(emu, 0x1f0, &s0);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);

  snapshot(emu, 0x1f0, &s1);
  assert(peek_data(emu, 0x200) == 0x44);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x1f0, &s2);
  same_state(&s0, &s2);
  assert(peek_data(emu, 0x200) == d0 && peek_attr(emu, 0x200) == a0);

  /* re-execute all three and land on the same state */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x1f0, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void ins_stack16(void)
{
  static const unsigned char code[] = {
    0x50,				/* push ax */
    0x58,				/* pop ax */
    0x53,				/* push bx */
    0x5b				/* pop bx */
  };
  x86emu_t *emu = emu_new();
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_AX = 0x7777;
  emu->x86.R_BX = 0x8888;
  emu->x86.R_SP = 0x3000;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  snapshot(emu, 0x2f00, &s0);
  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2f00, &s1);

  assert(peek_data(emu, 0x2ffe) == 0x88);	/* push bx */

  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2f00, &s2);
  same_state(&s0, &s2);
  assert(!page_materialized(emu, 0x2ffe));

  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2f00, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void ins_movs16(void)
{
  static const unsigned char code[] = {
    0xb9, 0x05, 0x00,			/* mov cx,5 */
    0xf3, 0xa4				/* rep movsb */
  };
  x86emu_t *emu = emu_new();
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  for(unsigned u = 0; u < 8; u++) x86emu_write_byte(emu, 0x210 + u, u + 1);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_SI = 0x210;
  emu->x86.R_DI = 0x260;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  snapshot(emu, 0x208, &s0);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* mov */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* rep */
  snapshot(emu, 0x208, &s1);

  assert(peek_data(emu, 0x260) == 1 && peek_data(emu, 0x264) == 5);
  assert(emu->x86.R_CX == 0 && emu->x86.R_SI == 0x215 && emu->x86.R_DI == 0x265);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x208, &s2);
  same_state(&s0, &s2);
  assert(peek_data(emu, 0x260) == 0);
  assert(emu->x86.R_CX == 0);

  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x208, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void ins_cmps_stos16(void)
{
  static const unsigned char code[] = {
    0xb9, 0x02, 0x00,			/* mov cx,2 */
    0xf3, 0xa7,				/* repe cmpsw */
    0xab				/* stosw */
  };
  x86emu_t *emu = emu_new();
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  x86emu_write_word(emu, 0x220, 0x1122);
  x86emu_write_word(emu, 0x222, 0x3344);
  x86emu_write_word(emu, 0x240, 0x1122);
  x86emu_write_word(emu, 0x242, 0x3344);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_SI = 0x220;
  emu->x86.R_DI = 0x240;
  emu->x86.R_AX = 0xabcd;
  emu->x86.R_CX = 0xabcd;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  snapshot(emu, 0x218, &s0);
  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x218, &s1);
  assert(peek_data(emu, 0x244) == 0xcd);

  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x218, &s2);
  same_state(&s0, &s2);
  assert(peek_data(emu, 0x244) == 0);

  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x218, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void ins_arith32(void)
{
  static const unsigned char code[] = {
    0xb8, 0x78, 0x56, 0x34, 0x12,		/* mov eax,0x12345678 */
    0x66, 0x05, 0x11, 0x11,			/* add ax,0x1111 */
    0x66, 0xa3, 0x00, 0x02, 0x00, 0x00	/* mov [0x200],ax */
  };
  x86emu_t *emu = emu_new();

  /* 32 bit code segment: default operand/address size 32 */
  emu->x86.R_CS_ACC |= (1 << 10);
  emu->x86.R_CS_LIMIT = emu->x86.R_DS_LIMIT = emu->x86.R_ES_LIMIT = ~0u;
  emu->x86.R_SS_LIMIT = ~0u;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_EAX == 0x12345678);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 0x6789);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(peek_data(emu, 0x200) == 0x89 && peek_data(emu, 0x201) == 0x67);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_EAX == 0x12345678);
  assert(peek_data(emu, 0x200) == 0 && peek_data(emu, 0x201) == 0);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_EIP == CODE_ADDR);

  x86emu_done(emu);
}

/*
 * memory group
 */
static void mem_attr_restore(void)
{
  static const unsigned char code[] = {
    0x8b, 0x06, 0x40, 0x02,			/* mov ax,[0x240] */
    0xff, 0x06, 0x40, 0x02			/* inc word [0x240] */
  };
  x86emu_t *emu = emu_new();
  unsigned char attr0[8], attr1[8];

  load_code(emu, CODE_ADDR, code, sizeof code);
  x86emu_write_word(emu, 0x240, 0x4242);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  peek_range(emu, 0x240, 2, NULL, attr0);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  peek_range(emu, 0x240, 2, NULL, attr1);
  assert(attr1[0] & X86EMU_ACC_R);		/* read marked */
  assert(emu->x86.R_AX == 0x4242);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  peek_range(emu, 0x240, 2, NULL, attr1);
  assert(!memcmp(attr0, attr1, 2));		/* access bits undone */

  x86emu_done(emu);
}

static void mem_sparse_page_undo(void)
{
  static const unsigned char code[] = {
    0xc7, 0x06, 0x00, 0x50, 0xaa, 0x55		/* mov word [0x5000],0x55aa */
  };
  x86emu_t *emu = emu_new();

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(!page_materialized(emu, 0x5000));
  assert(peek_data(emu, 0x5000) == 0xff);

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(page_materialized(emu, 0x5000));
  assert(peek_data(emu, 0x5000) == 0xaa);

  x86emu_history_stats_t st;
  x86emu_history_stats(emu, &st);
  assert(st.page_creates >= 1);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(!page_materialized(emu, 0x5000));
  assert(peek_data(emu, 0x5000) == 0xff);
  assert(peek_attr(emu, 0x5000) == (X86EMU_PERM_RWX & 0xff));

  x86emu_history_stats(emu, &st);
  assert(st.page_creates == 0);

  x86emu_done(emu);
}

static void mem_rep_perm_fail(void)
{
  static const unsigned char code[] = {
    0xb9, 0x20, 0x00,			/* mov cx,0x20 */
    0xbe, 0xf0, 0x2f,			/* mov si,0x2ff0 */
    0xbf, 0xf0, 0x2f,			/* mov di,0x2ff0 */
    0xa5,				/* one movsw (successful step) */
    0xf3, 0xa4				/* rep movsb, crosses into read-only */
  };
  x86emu_t *emu = emu_new();
  unsigned char before_d[64], before_a[64], after_d[64], after_a[64];
  unsigned saved_invalid;
  snap_t s_ok, s_now;

  for(unsigned u = 0; u < 64; u++) x86emu_write_byte(emu, 0x2fc0 + u, 0xa5);

  /* 0x2000..0x2fff writable, 0x3000.. read-only */
  x86emu_set_perm(emu, 0x2000, 0x2fff, X86EMU_PERM_RWX | X86EMU_PERM_VALID);
  x86emu_set_perm(emu, 0x3000, 0x3fff, X86EMU_PERM_R | X86EMU_PERM_VALID);

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  /* one successful step so there is older history to keep */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* mov cx */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* mov si */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* mov di */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* movsw */
  snapshot(emu, 0x2ff0, &s_ok);

  peek_range(emu, 0x2fc0, 64, before_d, before_a);
  saved_invalid = emu->mem->invalid;

  /* the REP copies a few bytes then hits the read-only page */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_PERM);

  peek_range(emu, 0x2fc0, 64, after_d, after_a);
  assert(!memcmp(before_d, after_d, 64));
  assert(!memcmp(before_a, after_a, 64));
  assert(emu->mem->invalid == saved_invalid);
  snapshot(emu, 0x2ff0, &s_now);
  same_state(&s_ok, &s_now);

  x86emu_history_stats_t st;
  x86emu_history_stats(emu, &st);
  assert(st.steps_perm == 1);
  assert(st.entries == 4);		/* the failed step was not published */

  /* earlier successful history is still undoable */
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_EIP == 0x109);	/* before the successful movsw */

  x86emu_done(emu);
}

static void mem_alias_mapping(void)
{
  static const unsigned char code[] = {
    0xf3, 0xa4				/* rep movsb */
  };
  unsigned char *host = calloc(1, X86EMU_PAGE_SIZE);
  unsigned char original[9];
  x86emu_t *emu = emu_new();

  assert(host);

  /* bytes 0x100.. are a small descending sequence */
  for(unsigned u = 0; u < 9; u++) host[0x100 + u] = (unsigned char) (0x40 + u);
  memcpy(original, host + 0x100, 9);

  /* two different guest pages share one host buffer */
  x86emu_set_page(emu, 0x10000, host);		/* guest 0x01000.. */
  x86emu_set_page(emu, 0x11000, host);		/* guest 0x11000.. */

  load_code(emu, CODE_ADDR, code, sizeof code);

  /* 32 bit segment so 0x0f0000 guest addresses are reachable */
  emu->x86.R_CS_ACC |= (1 << 10);
  emu->x86.R_CS_LIMIT = emu->x86.R_DS_LIMIT = emu->x86.R_ES_LIMIT = ~0u;
  emu->x86.R_SS_LIMIT = ~0u;

  /*
   * src -> guest 0x10100, dst -> guest 0x11101.  Both resolve to the same
   * host storage, shifted by one byte, so the REP reads and writes
   * overlapping bytes repeatedly.  Undo has to walk the records backwards.
   */
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_CX = 8;
  emu->x86.R_ESI = 0x10100;
  emu->x86.R_EDI = 0x11101;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_CX == 0);

  /*
   * Forward: every destination byte is 0x40 (the first source byte,
   * re-read through the alias after each store).
   */
  assert(host[0x100] == 0x40 && host[0x108] == 0x40 && host[0x109] == 0x00);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(!memcmp(host + 0x100, original, 9));
  assert(emu->x86.R_CX == 8);

  x86emu_done(emu);
  free(host);
}

static void mem_repeated_write(void)
{
  static const unsigned char code[] = {
    0xf3, 0xab				/* rep stosw */
  };
  x86emu_t *emu = emu_new();

  load_code(emu, CODE_ADDR, code, sizeof code);
  x86emu_write_word(emu, 0x260, 0x1111);
  x86emu_write_word(emu, 0x262, 0x2222);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_AX = 0x9999;
  emu->x86.R_DI = 0x260;
  emu->x86.R_CX = 2;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(peek_data(emu, 0x260) == 0x99 && peek_data(emu, 0x262) == 0x99);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(peek_data(emu, 0x260) == 0x11 && peek_data(emu, 0x261) == 0x11);
  assert(peek_data(emu, 0x262) == 0x22 && peek_data(emu, 0x263) == 0x22);

  x86emu_done(emu);
}

static void mem_peek_unmaterialized(void)
{
  x86emu_t *emu = emu_new();
  unsigned char data[4], attr[4];

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  /* addresses never touched before */
  assert(x86emu_history_peek(emu, 0x80000, 4, data, attr) == X86EMU_HISTORY_OK);
  for(unsigned u = 0; u < 4; u++) {
    assert(data[u] == 0xff);
    assert(attr[u] == (X86EMU_PERM_RWX & 0xff));
  }
  assert(!page_materialized(emu, 0x80000));

  x86emu_history_stats_t st;
  x86emu_history_stats(emu, &st);
  assert(st.page_creates == 0);

  x86emu_done(emu);
}

static void mem_stats_untouched_map(void)
{
  static const unsigned char code[] = {
    0xc7, 0x06, 0x00, 0x20, 0x34, 0x12	/* mov word [0x2000],0x1234 */
  };
  unsigned char *big = calloc(1, 1 << 20);
  x86emu_t *plain = emu_new();
  x86emu_t *mapped = emu_new();
  x86emu_history_stats_t a, b;

  assert(big);

  /* map an extra 1 MiB of host storage, none of it is accessed */
  for(unsigned u = 0; u < (1 << 20) / X86EMU_PAGE_SIZE; u++) {
    x86emu_set_page(mapped, 0x40000 + u * X86EMU_PAGE_SIZE, big + u * X86EMU_PAGE_SIZE);
  }

  load_code(plain, CODE_ADDR, code, sizeof code);
  load_code(mapped, CODE_ADDR, code, sizeof code);
  plain->x86.R_EIP = CODE_ADDR;
  mapped->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(plain) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_enable(mapped) == X86EMU_HISTORY_ENABLE_OK);

  assert(x86emu_history_step(plain) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(mapped) == X86EMU_HISTORY_OK);

  x86emu_history_stats(plain, &a);
  x86emu_history_stats(mapped, &b);

  /* the two byte write has exactly the same before-image footprint */
  assert(a.data_bytes == 2);
  assert(b.data_bytes == a.data_bytes);
  assert(b.data_bytes <= 2);
  assert(b.entries == a.entries);

  x86emu_done(plain);
  x86emu_done(mapped);
  free(big);
}

/*
 * barriers group
 */
static unsigned barrier_count;

static int count_intr(x86emu_t *emu, u8 num, unsigned type)
{
  (void) emu; (void) num; (void) type;
  barrier_count++;
  return 1;
}

static void count_cpuid(x86emu_t *emu)
{
  (void) emu;
  barrier_count++;
}

static unsigned count_memio(x86emu_t *emu, u32 addr, u32 *val, unsigned type)
{
  (void) emu; (void) addr; (void) val; (void) type;
  barrier_count++;
  return 0;
}

static void check_barrier_no_effect(x86emu_t *emu, unsigned code_addr, unsigned len)
{
  unsigned char d0[16], a0[16], d1[16], a1[16];

  peek_range(emu, code_addr, len, d0, a0);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_BARRIER);
  peek_range(emu, code_addr, len, d1, a1);
  assert(!memcmp(d0, d1, len) && !memcmp(a0, a1, len));
}

static void bar_port_io(void)
{
  static const unsigned char code[] = {
    0xba, 0x78, 0x00,			/* mov dx,0x78 (successful step) */
    0xec				/* in al,dx */
  };
  x86emu_t *emu = emu_new();
  unsigned io_stats_before = emu->io.stats_i[0x78];

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);	/* mov dx */

  check_barrier_no_effect(emu, CODE_ADDR + 3, 1);
  assert(emu->x86.R_EIP == CODE_ADDR + 3);
  assert(emu->io.stats_i[0x78] == io_stats_before);

  x86emu_history_stats_t st;
  x86emu_history_stats(emu, &st);
  assert(st.steps_barrier == 1);
  assert(st.entries == 1);		/* the barrier step was not published */

  x86emu_done(emu);
}

static void bar_cpuid(void)
{
  static const unsigned char code[] = {
    0x0f, 0xa2				/* cpuid */
  };
  x86emu_t *emu = emu_new();

  barrier_count = 0;
  x86emu_set_cpuid_handler(emu, count_cpuid);

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_BARRIER);
  assert(barrier_count == 0);		/* handler was not called */
  assert(emu->x86.R_EIP == CODE_ADDR);
  assert(emu->x86.R_EAX == 0);

  x86emu_done(emu);
}

static void bar_rdtsc(void)
{
  static const unsigned char code[] = {
    0x0f, 0x31				/* rdtsc */
  };
  x86emu_t *emu = emu_new();

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_EAX = 0xdeadbeef;
  emu->x86.msr_perm[0x10] = 0;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_BARRIER);
  assert(emu->x86.R_EAX == 0xdeadbeef);
  assert(emu->x86.msr_perm[0x10] == 0);
  assert(emu->x86.R_EIP == CODE_ADDR);

  x86emu_done(emu);
}

static void bar_pending_intr(void)
{
  static const unsigned char code[] = {
    0x90,				/* nop */
    0xf4				/* hlt */
  };
  x86emu_t *emu = emu_new();

  barrier_count = 0;
  x86emu_intr_handler_t old = x86emu_set_intr_handler(emu, count_intr);

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  /* the pending interrupt is handled before the next instruction */
  x86emu_intr_raise(emu, 0x20, INTR_TYPE_SOFT, 0);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_BARRIER);
  assert(barrier_count == 0);
  assert(emu->x86.R_EIP == CODE_ADDR);
  assert(emu->x86.intr_type != 0);	/* still pending, not consumed */

  x86emu_set_intr_handler(emu, old);
  x86emu_done(emu);
}

static int count_code(x86emu_t *emu)
{
  (void) emu;
  barrier_count++;
  return 0;
}

static void bar_reject_custom(void)
{
  x86emu_t *emu = emu_new();

  x86emu_set_memio_handler(emu, count_memio);
  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_HANDLER);
  x86emu_set_memio_handler(emu, NULL);
  x86emu_done(emu);

  emu = emu_new();
  x86emu_set_code_handler(emu, count_code);
  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_HANDLER);
  x86emu_done(emu);
}

/*
 * branching group
 */
static void br_cond_jump(void)
{
  static const unsigned char code[] = {
    0xb8, 0x05, 0x00,			/* mov ax,5 */
    0x3d, 0x05, 0x00,			/* cmp ax,5 */
    0x74, 0x03,				/* jz +3 */
    0xb8, 0x00, 0x00,			/* mov ax,0 (skipped) */
    0xb8, 0x99, 0x00,			/* mov ax,0x99 */
    0xf4				/* hlt */
  };
  x86emu_t *emu = emu_new();
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  snapshot(emu, CODE_ADDR, &s0);
  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, CODE_ADDR, &s1);
  assert(emu->x86.R_EIP == CODE_ADDR + 14 && emu->x86.R_AX == 0x99);

  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, CODE_ADDR, &s2);
  same_state(&s0, &s2);

  for(unsigned u = 0; u < 4; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, CODE_ADDR, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void br_call_ret(void)
{
  static const unsigned char code[] = {
    0xe8, 0x03, 0x00,			/* call +3 -> 0x108 */
    0xf4,				/* hlt (return target) */
    0x90, 0x90,				/* filler */
    0xb8, 0x42, 0x00,			/* mov ax,0x42 */
    0xc3				/* ret */
  };
  x86emu_t *emu = emu_new();
  snap_t s0, s1, s2;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_SP = 0x3000;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  snapshot(emu, 0x2ff0, &s0);
  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2ff0, &s1);
  assert(emu->x86.R_AX == 0x42);
  assert(peek_data(emu, 0x2ffe) == 0x03 && peek_data(emu, 0x2fff) == 0x01);
  assert(emu->x86.R_SP == 0x3000);

  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2ff0, &s2);
  same_state(&s0, &s2);
  assert(emu->x86.R_AX == 0);
  assert(!page_materialized(emu, 0x2ffe));

  for(unsigned u = 0; u < 3; u++) assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  snapshot(emu, 0x2ff0, &s2);
  same_state(&s1, &s2);

  x86emu_done(emu);
}

static void br_new_branch_after_back(void)
{
  static const unsigned char code[] = {
    0x40,				/* inc ax */
    0x40,				/* inc ax */
    0x40				/* inc ax */
  };
  x86emu_t *emu = emu_new();

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_AX = 0;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 2);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 1);

  /* branch off: change a plain register, then step again */
  emu->x86.R_AX = 0x100;
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 0x101);

  x86emu_history_stats_t st;
  x86emu_history_stats(emu, &st);
  assert(st.entries == 2);		/* old future is gone */

  /* stepping back lands on the branch point, not the old future */
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 0x100);
  assert(emu->x86.R_EIP == CODE_ADDR + 1);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);
  assert(emu->x86.R_AX == 0);
  assert(x86emu_history_back(emu) == X86EMU_HISTORY_EMPTY);

  x86emu_done(emu);
}

static void br_hlt_back(void)
{
  static const unsigned char code[] = {
    0x40,				/* inc ax */
    0xf4				/* hlt */
  };
  x86emu_t *emu = emu_new();
  snap_t s_hlt, s_back;

  load_code(emu, CODE_ADDR, code, sizeof code);
  emu->x86.R_EIP = CODE_ADDR;
  emu->x86.R_AX = 0x10;

  assert(x86emu_history_enable(emu) == X86EMU_HISTORY_ENABLE_OK);

  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_HLT);
  assert((emu->x86.mode & 0x80) != 0);
  assert(emu->x86.R_EIP == CODE_ADDR + 1);

  /* halted: nothing more to execute */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_HLT);

  snapshot(emu, CODE_ADDR, &s_hlt);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);	/* undo hlt */
  assert((emu->x86.mode & 0x80) == 0);
  assert(emu->x86.R_EIP == CODE_ADDR + 1);
  snapshot(emu, CODE_ADDR, &s_back);

  assert(x86emu_history_back(emu) == X86EMU_HISTORY_OK);	/* undo inc */
  assert(emu->x86.R_AX == 0x10);

  /* rerun to the same halted state */
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_OK);
  assert(x86emu_history_step(emu) == X86EMU_HISTORY_HLT);
  snapshot(emu, CODE_ADDR, &s_back);
  same_state(&s_hlt, &s_back);

  x86emu_done(emu);
}

void register_contract(void)
{
  /* instructions */
  contract_add("instructions", "arith16", ins_arith16);
  contract_add("instructions", "stack16", ins_stack16);
  contract_add("instructions", "movs16", ins_movs16);
  contract_add("instructions", "cmps_stos16", ins_cmps_stos16);
  contract_add("instructions", "arith32", ins_arith32);

  /* memory */
  contract_add("memory", "attr_restore", mem_attr_restore);
  contract_add("memory", "sparse_page_undo", mem_sparse_page_undo);
  contract_add("memory", "rep_perm_fail", mem_rep_perm_fail);
  contract_add("memory", "alias_mapping", mem_alias_mapping);
  contract_add("memory", "repeated_write", mem_repeated_write);
  contract_add("memory", "peek_unmaterialized", mem_peek_unmaterialized);
  contract_add("memory", "stats_untouched_map", mem_stats_untouched_map);

  /* barriers */
  contract_add("barriers", "port_io", bar_port_io);
  contract_add("barriers", "cpuid", bar_cpuid);
  contract_add("barriers", "rdtsc", bar_rdtsc);
  contract_add("barriers", "pending_intr", bar_pending_intr);
  contract_add("barriers", "reject_custom", bar_reject_custom);

  /* branching */
  contract_add("branching", "cond_jump", br_cond_jump);
  contract_add("branching", "call_ret", br_call_ret);
  contract_add("branching", "new_branch_after_back", br_new_branch_after_back);
  contract_add("branching", "hlt_back", br_hlt_back);
}
