/****************************************************************************
*
* Contract tests for the reversible debugging mode (x86emu_history_*).
*
* Registered through baseline/contract.h in the four fixed groups
* instructions, memory, barriers and branching. Every program is a small
* deterministic byte sequence executed through the public history API.
*
****************************************************************************/


#include "x86emu.h"
#include "contract.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CHECK(cond) do { \
  if(!(cond)) { \
    fprintf(stderr, "CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    abort(); \
  } \
} while(0)

#define CODE_BASE	0x100u

struct rsnap {
  u32 eax, ebx, ecx, edx, esi, edi, ebp, esp, eip, flg;
  u16 cs;
};

static unsigned cpuid_calls;
static unsigned intr_calls;

static void counting_cpuid(x86emu_t *emu)
{
  (void) emu;
  cpuid_calls++;
}

static int counting_intr(x86emu_t *emu, u8 num, unsigned type)
{
  (void) emu;
  (void) num;
  (void) type;
  intr_calls++;
  return 0;
}

static unsigned dummy_memio(x86emu_t *emu, u32 addr, u32 *val, unsigned type)
{
  (void) emu;
  (void) addr;
  (void) val;
  (void) type;
  return 0;
}

static int dummy_code(x86emu_t *emu)
{
  (void) emu;
  return 0;
}

static x86emu_t *new_emu(int mode32)
{
  x86emu_t *emu = x86emu_new(X86EMU_PERM_RWX, 0);

  CHECK(emu);

  x86emu_set_seg_register(emu, emu->x86.R_CS_SEL, 0);
  x86emu_set_seg_register(emu, emu->x86.R_DS_SEL, 0);
  x86emu_set_seg_register(emu, emu->x86.R_ES_SEL, 0);
  x86emu_set_seg_register(emu, emu->x86.R_SS_SEL, 0);

  if(mode32) {
    emu->x86.R_CS_ACC = 0x49b;		/* 32 bit default size (D bit) */
    emu->x86.R_SS_ACC = 0x493;
  }

  emu->x86.R_EIP = CODE_BASE;
  emu->x86.R_ESP = 0x8000;

  return emu;
}

static void load_code(x86emu_t *emu, const unsigned char *code, unsigned len)
{
  unsigned i;

  for(i = 0; i < len; i++) {
    x86emu_write_byte(emu, CODE_BASE + i, code[i]);
  }
}

static void snap_regs(x86emu_t *emu, struct rsnap *s)
{
  memset(s, 0, sizeof *s);
  s->eax = emu->x86.R_EAX;
  s->ebx = emu->x86.R_EBX;
  s->ecx = emu->x86.R_ECX;
  s->edx = emu->x86.R_EDX;
  s->esi = emu->x86.R_ESI;
  s->edi = emu->x86.R_EDI;
  s->ebp = emu->x86.R_EBP;
  s->esp = emu->x86.R_ESP;
  s->eip = emu->x86.R_EIP;
  s->flg = emu->x86.R_EFLG;
  s->cs = emu->x86.R_CS;
}

static int same_snap(const struct rsnap *a, const struct rsnap *b)
{
  return !memcmp(a, b, sizeof *a);
}

static unsigned char peek_b(x86emu_t *emu, unsigned addr)
{
  unsigned char v = 0;

  x86emu_history_peek(emu, addr, 1, &v, NULL);
  return v;
}

static unsigned char peek_attr(x86emu_t *emu, unsigned addr)
{
  unsigned char v = 0;

  x86emu_history_peek(emu, addr, 1, NULL, &v);
  return v;
}

static void enable_or_die(x86emu_t *emu)
{
  CHECK(x86emu_history_enable(emu) == 0);
}

/* Replay exactly n recorded steps (the count read before undoing). */
static void replay_n(x86emu_t *emu, unsigned n)
{
  unsigned k;

  for(k = 0; k < n; k++) {
    int r = x86emu_history_step(emu);

    CHECK(r == X86EMU_HIST_OK || r == X86EMU_HIST_HLT);
  }
}

/*----------------------------- instructions -----------------------------*/

/* 16 bit arithmetic: register result and flags undo and re-execute. */
static void case_arith16(void)
{
  /* mov ax,0; add ax,1; add ax,ffff */
  const unsigned char code[] = {
    0xb8, 0x00, 0x00,
    0x05, 0x01, 0x00,
    0x05, 0xff, 0xff
  };
  x86emu_t *emu = new_emu(0);
  struct rsnap s0, s1, s2, s3, t;
  x86emu_history_stats_t st;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &s1);
  CHECK(emu->x86.R_AX == 0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &s2);
  CHECK(emu->x86.R_AX == 1);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &s3);
  CHECK(emu->x86.R_AX == 0);
  CHECK(emu->x86.R_FLG & F_CF);

  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 3);

  /* stepwise back */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &t);
  CHECK(same_snap(&t, &s2));

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &t);
  CHECK(same_snap(&t, &s1));

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &t);
  CHECK(same_snap(&t, &s0));
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_EMPTY);

  /* re-execute reaches the identical state */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  snap_regs(emu, &t);
  CHECK(same_snap(&t, &s3));

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* 32 bit arithmetic plus a memory write; prefixes stay one step. */
static void case_arith32(void)
{
  /* mov eax,12345678h; add eax,1; mov [3000h],eax; 66h mov ax,1234h */
  const unsigned char code[] = {
    0xb8, 0x78, 0x56, 0x34, 0x12,
    0x05, 0x01, 0x00, 0x00, 0x00,
    0xa3, 0x00, 0x30, 0x00, 0x00,
    0x66, 0xb8, 0x34, 0x12
  };
  x86emu_t *emu = new_emu(1);
  struct rsnap s0, s3;
  unsigned depth_before;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_EAX == 0x12345678);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_EAX == 0x12345679);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x3000) == 0x79);
  CHECK(peek_b(emu, 0x3003) == 0x12);

  depth_before = 3;
  /* the prefixed instruction is still exactly one step */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  {
    x86emu_history_stats_t st;
    x86emu_history_get_stats(emu, &st);
    CHECK(st.depth == depth_before + 1);
  }
  CHECK(emu->x86.R_AX == 0x1234);

  snap_regs(emu, &s3);

  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }
  /* the memory write disappeared with the history: byte is unmaterialized */
  CHECK(peek_b(emu, 0x3000) == 0xff);

  replay_n(emu, 4);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s3));
  }
  CHECK(peek_b(emu, 0x3000) == 0x79);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* push/pop and near call/ret exercise stack reads and writes. */
static void case_stack16(void)
{
  /* push ax; push 1234h; pop bx; pop cx; call l; nop; l: ret */
  const unsigned char code[] = {
    0x50,
    0x68, 0x34, 0x12,
    0x5b,
    0x59,
    0xe8, 0x01, 0x00,
    0x90,
    0xc3
  };
  x86emu_t *emu = new_emu(0);
  struct rsnap s0, send;

  emu->x86.R_AX = 0xabcd;
  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* push ax */
  CHECK(emu->x86.R_SP == 0x7ffe);
  CHECK(peek_b(emu, 0x7ffe) == 0xcd);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* push imm */
  CHECK(emu->x86.R_SP == 0x7ffc);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* pop bx */
  CHECK(emu->x86.R_BX == 0x1234);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* pop cx */
  CHECK(emu->x86.R_CX == 0xabcd);
  CHECK(emu->x86.R_SP == 0x8000);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* call */
  CHECK(emu->x86.R_EIP == CODE_BASE + 10);
  CHECK(emu->x86.R_SP == 0x7ffe);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* ret */
  CHECK(emu->x86.R_SP == 0x8000);
  CHECK(emu->x86.R_EIP == CODE_BASE + 9);

  snap_regs(emu, &send);

  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }

  replay_n(emu, 6);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &send));
  }

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* REP MOVS/STOS and CMPS, each a single reversible step. */
static void case_string_ops(void)
{
  /* rep movsb (cx=2); rep stosb (cx=4); cmpsb */
  const unsigned char code[] = {
    0xf3, 0xa4,
    0xf3, 0xaa,
    0xa6
  };
  x86emu_t *emu = new_emu(0);
  x86emu_history_stats_t st;

  x86emu_write_byte(emu, 0x7000, 0x91);
  x86emu_write_byte(emu, 0x7001, 0x92);
  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  emu->x86.R_CX = 2;
  emu->x86.R_SI = 0x7000;
  emu->x86.R_DI = 0x7100;

  /* REP MOVSB counts as one step */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 1);
  CHECK(emu->x86.R_CX == 0);
  CHECK(emu->x86.R_SI == 0x7002);
  CHECK(emu->x86.R_DI == 0x7102);
  CHECK(peek_b(emu, 0x7100) == 0x91);
  CHECK(peek_b(emu, 0x7101) == 0x92);

  /* REP STOSB one step */
  emu->x86.R_CX = 4;
  emu->x86.R_DI = 0x6000;
  emu->x86.R_AL = 0x42;
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 2);
  CHECK(emu->x86.R_CX == 0);
  CHECK(emu->x86.R_DI == 0x6004);
  CHECK(peek_b(emu, 0x6000) == 0x42);
  CHECK(peek_b(emu, 0x6003) == 0x42);

  /* CMPSB only changes registers/flags/access attrs */
  emu->x86.R_SI = 0x7000;
  emu->x86.R_DI = 0x7100;
  {
    u32 flg_before = emu->x86.R_FLG;
    CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
    CHECK(emu->x86.R_FLG != flg_before);
    CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
    CHECK(emu->x86.R_FLG == flg_before);
  }

  /* undo everything. 0x6000 was a lazily created page and vanishes again
   * (0xff); 0x7100 shares the page materialized before the history, so
   * its data is restored in place to the original zero byte. */
  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_EMPTY);
  CHECK(peek_b(emu, 0x7100) == 0x00);
  CHECK(peek_b(emu, 0x6000) == 0xff);
  CHECK(emu->x86.R_CX == 2);
  CHECK(emu->x86.R_DI == 0x7100);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* HLT is a recorded step that can be undone and replayed. */
static void case_hlt(void)
{
  const unsigned char code[] = { 0xf4, 0x90 };
  x86emu_t *emu = new_emu(0);
  struct rsnap s0;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_HLT);
  CHECK(emu->x86.mode & _MODE_HALTED);

  /* a halted CPU refuses further steps until backed up */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_HLT);

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(!(emu->x86.mode & _MODE_HALTED));
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }

  /* replay the same HLT and get the same stop state */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_HLT);
  CHECK(emu->x86.mode & _MODE_HALTED);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);

  /* after backing out the HLT the following NOP executes normally */
  emu->x86.R_EIP = CODE_BASE + 1;
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_EIP == CODE_BASE + 2);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* two byte (0x0f escape) non barrier opcodes execute and undo. */
static void case_two_byte_setcc(void)
{
  /* xor ax,ax; sete al; setnz cl */
  const unsigned char code[] = {
    0x31, 0xc0,
    0x0f, 0x94, 0xc0,
    0x0f, 0x95, 0xc1
  };
  x86emu_t *emu = new_emu(0);
  struct rsnap s0, send;
  unsigned n;
  x86emu_history_stats_t st;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* xor ax,ax */
  CHECK(emu->x86.R_FLG & F_ZF);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* sete al */
  CHECK(emu->x86.R_AL == 1);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* setnz cl */
  CHECK(emu->x86.R_CL == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 8);

  x86emu_history_get_stats(emu, &st);
  n = st.depth;
  snap_regs(emu, &send);

  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }

  replay_n(emu, n);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &send));
  }
  CHECK(emu->x86.R_AL == 1);
  CHECK(emu->x86.R_CL == 0);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* after disabling, x86emu_run keeps its original semantics. */
static void case_plain_run_unchanged(void)
{
  const unsigned char code[] = {
    0xb8, 0x34, 0x12,			/* mov ax,1234h */
    0xa3, 0x00, 0x02,			/* mov [200h],ax */
    0xf4				/* hlt */
  };
  x86emu_t *emu = new_emu(0);
  unsigned rs;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(x86emu_history_disable(emu) == 0);

  emu->x86.R_EIP = CODE_BASE;
  emu->max_instr = 100;
  rs = x86emu_run(emu, X86EMU_RUN_MAX_INSTR);
  CHECK(!(rs & X86EMU_RUN_MAX_INSTR));
  CHECK(emu->x86.R_AX == 0x1234);
  CHECK(x86emu_read_word(emu, 0x200) == 0x1234);

  x86emu_done(emu);
}

/*-------------------------------- memory --------------------------------*/

/* Cross page REP write hits an unwritable position: the whole transaction
 * (registers, bytes, VALID/access bits, invalid flag) is rolled back. */
static void case_rep_cross_page_fail(void)
{
  const unsigned char code[] = { 0x90, 0xf3, 0xaa };	/* nop; rep stosb */
  x86emu_t *emu = new_emu(0);
  x86emu_history_stats_t st;
  unsigned i;
  unsigned char attr_before[8], attr_after[8];
  unsigned eip_after_nop;

  /* four writable bytes ending exactly at a page boundary ... */
  x86emu_set_perm(emu, 0x2ffc, 0x2fff, X86EMU_PERM_RWX);
  /* ... and the next page is readable but not writable */
  x86emu_set_perm(emu, 0x3000, 0x3007, X86EMU_PERM_RX);

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  /* a successful step first */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  eip_after_nop = emu->x86.R_EIP;
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 1);

  emu->x86.R_CX = 8;
  emu->x86.R_DI = 0x2ffc;
  emu->x86.R_AL = 0x5a;

  x86emu_history_peek(emu, 0x3000, 8, NULL, attr_before);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_PERM);

  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 1);		/* the failed step published nothing */
  CHECK(st.perm_fails == 1);

  /* registers restored */
  CHECK(emu->x86.R_CX == 8);
  CHECK(emu->x86.R_DI == 0x2ffc);
  CHECK(emu->x86.R_EIP == eip_after_nop);

  /* the first four stores were rolled back: set_perm() materialized this
   * page as zeroed data, so the original data is 0x00 with no access bits */
  for(i = 0; i < 4; i++) {
    CHECK(peek_b(emu, 0x2ffc + i) == 0x00);
    CHECK(!(peek_attr(emu, 0x2ffc + i) &
      (X86EMU_ACC_W | X86EMU_ACC_INVALID)));
  }
  x86emu_history_peek(emu, 0x3000, 8, NULL, attr_after);
  CHECK(!memcmp(attr_before, attr_after, sizeof attr_before));

  /* the earlier successful NOP step can still be undone */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_EIP == CODE_BASE);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_EMPTY);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* Two guest pages aliased to one host buffer; undo restores host storage. */
static void case_external_alias(void)
{
  static unsigned char host[2 * X86EMU_PAGE_SIZE];
  const unsigned char code[] = {
    0xc6, 0x06, 0x00, 0x30, 0x11,	/* mov byte [3000h],11h */
    0xc6, 0x06, 0x00, 0x40, 0x22	/* mov byte [4000h],22h */
  };
  x86emu_t *emu = new_emu(0);

  memset(host, 0x77, sizeof host);
  x86emu_set_page(emu, 0x3000, host);
  x86emu_set_page(emu, 0x4000, host);	/* same host storage */

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x11);
  CHECK(peek_b(emu, 0x4000) == 0x11);	/* alias sees the store */

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x22);

  /* reverse undo must recover the true original host content */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x11);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x77);
  CHECK(peek_b(emu, 0x3000) == 0x77);
  CHECK(peek_b(emu, 0x4000) == 0x77);

  /* replay and leave the mapping intact, restored in place */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x11);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(host[0] == 0x77);

  x86emu_history_disable(emu);
  CHECK(x86emu_read_byte(emu, 0x3000) == 0x77);
  CHECK(x86emu_read_byte(emu, 0x4000) == 0x77);

  x86emu_done(emu);
}

/* A REP that rewrites the same storage repeatedly still restores originals
 * because only the first touch of each byte is recorded. */
static void case_rep_overlap(void)
{
  const unsigned char code[] = { 0xf3, 0xa4 };	/* rep movsb */
  x86emu_t *emu = new_emu(0);

  x86emu_write_byte(emu, 0x6000, 0xa1);
  x86emu_write_byte(emu, 0x6001, 0xa2);
  x86emu_write_byte(emu, 0x6002, 0xa3);
  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  emu->x86.R_CX = 3;
  emu->x86.R_SI = 0x6000;
  emu->x86.R_DI = 0x6000;	/* source and destination overlap fully */

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x6000) == 0xa1);
  CHECK(peek_b(emu, 0x6001) == 0xa2);
  CHECK(peek_b(emu, 0x6002) == 0xa3);

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x6000) == 0xa1);
  CHECK(peek_b(emu, 0x6001) == 0xa2);
  CHECK(peek_b(emu, 0x6002) == 0xa3);
  CHECK(emu->x86.R_CX == 3);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* A page materialized lazily by a step goes back to unmaterialized. */
static void case_sparse_page(void)
{
  const unsigned char code[] = {
    0xc6, 0x06, 0x00, 0x50, 0x33	/* mov byte [5000h],33h */
  };
  x86emu_t *emu = new_emu(0);
  x86emu_history_stats_t st;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  /* untouched address reads as 0xff with the default attribute */
  CHECK(peek_b(emu, 0x5000) == 0xff);
  CHECK(peek_attr(emu, 0x5000) == X86EMU_PERM_RWX);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x5000) == 0x33);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.page_events >= 1);

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x5000) == 0xff);
  CHECK(peek_attr(emu, 0x5000) == X86EMU_PERM_RWX);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* Preimage size tracks touched bytes only; a 1 MiB untouched mapping and
 * repeated writes do not inflate it. */
static void case_stats_sparse_preimages(void)
{
  static unsigned char big[1u << 20];
  /* two copies of: 66 c7 05 <disp32> <imm16>  (16 bit mov [1000h],5678h) */
  const unsigned char code[] = {
    0x66, 0xc7, 0x05, 0x00, 0x10, 0x00, 0x00, 0x78, 0x56,
    0x66, 0xc7, 0x05, 0x00, 0x10, 0x00, 0x00, 0x78, 0x56
  };
  x86emu_t *emu, *ref;
  x86emu_history_stats_t st, ref_st;
  unsigned page;

  /*
   * Each 9 byte instruction touches 9 distinct fetch bytes (data+attr
   * preimages) plus the two written data bytes, i.e. exactly 11 of each,
   * independent of how much other memory is mapped.
   */
  enum { STEP_DELTA = 9 + 2 };

  emu = new_emu(1);

  /* map an extra 1 MiB (256 pages) without accessing any of it */
  for(page = 0; page < 256; page++) {
    x86emu_set_page(emu, 0x100000 + page * X86EMU_PAGE_SIZE,
      big + page * X86EMU_PAGE_SIZE);
  }

  /* materialize the target page before enabling so the writes record
   * per-byte preimages rather than a page-creation event */
  x86emu_write_word(emu, 0x1000, 0);

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 1);
  CHECK(st.data_bytes == STEP_DELTA);
  CHECK(st.attr_bytes == STEP_DELTA);
  CHECK(peek_b(emu, 0x1000) == 0x78);
  CHECK(peek_b(emu, 0x1001) == 0x56);

  /* the same two-byte write again adds exactly the same preimages */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 2);
  CHECK(st.data_bytes == 2 * STEP_DELTA);
  CHECK(st.attr_bytes == 2 * STEP_DELTA);

  /* shrinking back releases the retained preimage bytes again */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 1);
  CHECK(st.data_bytes == STEP_DELTA);
  CHECK(st.attr_bytes == STEP_DELTA);

  x86emu_history_disable(emu);

  /* an identical emulator without the 1 MiB mapping keeps identical
   * preimage accounting: untouched mappings reserve nothing */
  ref = new_emu(1);
  x86emu_write_word(ref, 0x1000, 0);
  load_code(ref, code, sizeof code);
  CHECK(x86emu_history_enable(ref) == 0);
  CHECK(x86emu_history_step(ref) == X86EMU_HIST_OK);
  CHECK(x86emu_history_step(ref) == X86EMU_HIST_OK);
  x86emu_history_get_stats(ref, &ref_st);
  CHECK(ref_st.data_bytes == 2 * STEP_DELTA);
  CHECK(ref_st.attr_bytes == 2 * STEP_DELTA);
  CHECK(ref_st.page_events == st.page_events);

  x86emu_history_disable(ref);
  x86emu_done(ref);
  x86emu_done(emu);
}

/* Official mutating entry points invalidate and release the history. */
static void case_invalidation(void)
{
  const unsigned char code[] = {
    0xb8, 0x01, 0x00, 0x40, 0x40
  }; /* mov ax,1; inc ax; inc ax */
  x86emu_t *emu = new_emu(0);
  x86emu_history_stats_t st;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);

  x86emu_write_byte(emu, 0x3000, 0x55);	/* public memory write */
  x86emu_history_get_stats(emu, &st);
  CHECK(st.enabled == 1);
  CHECK(st.depth == 0);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_EMPTY);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_reset_access_stats(emu);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  x86emu_set_perm(emu, 0x4000, 0x4000, X86EMU_PERM_RW);
  x86emu_history_get_stats(emu, &st);
  CHECK(st.depth == 0);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/*------------------------------- barriers -------------------------------*/

static void case_barrier_no_host_side_effects(void)
{
  /* 0x100 in al,40h | 0x102 out dx,al | 0x103 int 20h | 0x105 icebp */
  const unsigned char code16[] = { 0xe4, 0x40, 0xee, 0xcd, 0x20, 0xf1 };
  const unsigned char code32[] = { 0x0f, 0x31, 0x0f, 0xa2 };
  x86emu_t *emu = new_emu(0);
  struct rsnap before, after;
  unsigned char attr_before, attr_after;
  unsigned io_before;

  emu->x86.R_DX = 0x40;
  x86emu_set_cpuid_handler(emu, counting_cpuid);
  x86emu_set_intr_handler(emu, counting_intr);

  load_code(emu, code16, sizeof code16);
  enable_or_die(emu);

  io_before = emu->io.stats_i[0x40];
  cpuid_calls = intr_calls = 0;

  /* IN: barrier, no port access, state untouched */
  snap_regs(emu, &before);
  attr_before = peek_attr(emu, CODE_BASE);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);
  snap_regs(emu, &after);
  CHECK(same_snap(&before, &after));
  attr_after = peek_attr(emu, CODE_BASE);
  CHECK(attr_before == attr_after);
  CHECK(emu->io.stats_i[0x40] == io_before);

  /* OUT */
  emu->x86.R_EIP = CODE_BASE + 2;
  snap_regs(emu, &before);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);
  snap_regs(emu, &after);
  CHECK(same_snap(&before, &after));
  CHECK(emu->io.stats_o[0x40] == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 2);

  /* software interrupt: counting handler must not run */
  emu->x86.R_EIP = CODE_BASE + 3;
  snap_regs(emu, &before);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);
  CHECK(intr_calls == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 3);

  /* INT1/ICEBP */
  emu->x86.R_EIP = CODE_BASE + 5;
  snap_regs(emu, &before);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);
  CHECK(intr_calls == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 5);

  x86emu_history_disable(emu);
  x86emu_done(emu);

  /* 32 bit timestamp and cpuid */
  emu = new_emu(1);
  load_code(emu, code32, sizeof code32);
  x86emu_set_cpuid_handler(emu, counting_cpuid);
  cpuid_calls = 0;
  enable_or_die(emu);

  snap_regs(emu, &before);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);	/* rdtsc */
  snap_regs(emu, &after);
  CHECK(same_snap(&before, &after));

  emu->x86.R_EIP = CODE_BASE + 2;
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_BARRIER);	/* cpuid */
  CHECK(cpuid_calls == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 2);

  {
    x86emu_history_stats_t st;
    x86emu_history_get_stats(emu, &st);
    CHECK(st.barriers == 2);
    CHECK(st.depth == 0);
  }

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* enable must reject custom memio/code handlers. */
static void case_enable_rejects_handlers(void)
{
  x86emu_t *emu = new_emu(0);
  x86emu_memio_handler_t old_memio;
  x86emu_code_handler_t old_code;

  old_memio = x86emu_set_memio_handler(emu, dummy_memio);
  CHECK(x86emu_history_enable(emu) != 0);
  x86emu_set_memio_handler(emu, old_memio);
  CHECK(x86emu_history_enable(emu) == 0);
  CHECK(x86emu_history_disable(emu) == 0);

  old_code = x86emu_set_code_handler(emu, dummy_code);
  CHECK(x86emu_history_enable(emu) != 0);
  x86emu_set_code_handler(emu, old_code);
  CHECK(x86emu_history_enable(emu) == 0);
  CHECK(x86emu_history_disable(emu) == 0);

  x86emu_done(emu);
}

/* peek never materializes pages and never changes access bits. */
static void case_peek_side_effect_free(void)
{
  const unsigned char code[] = {
    0xc6, 0x06, 0x00, 0x50, 0x33	/* mov byte [5000h],33h */
  };
  x86emu_t *emu = new_emu(0);
  unsigned char data[4], attr[4];

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  memset(data, 0, sizeof data);
  memset(attr, 0, sizeof attr);
  x86emu_history_peek(emu, 0x9000, 4, data, attr);
  CHECK(data[0] == 0xff && data[3] == 0xff);
  CHECK(attr[0] == X86EMU_PERM_RWX);
  /* still unmaterialized */
  CHECK(peek_b(emu, 0x9000) == 0xff);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(peek_b(emu, 0x5000) == 0x33);
  {
    unsigned char a = peek_attr(emu, 0x5000);
    unsigned char again;
    x86emu_history_peek(emu, 0x5000, 1, NULL, &again);
    CHECK(again == a);		/* no new access bit */
  }

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/*------------------------------ branching -------------------------------*/

static void case_jumps16(void)
{
  /* jmp +2; nop; nop; xor ax,ax; jz +2; nop; nop; or al,1; jz +2 */
  const unsigned char code[] = {
    0xeb, 0x02, 0x90, 0x90,
    0x31, 0xc0,
    0x74, 0x02, 0x90, 0x90,
    0x0c, 0x01,
    0x74, 0x02, 0x90, 0x90
  };
  x86emu_t *emu = new_emu(0);
  struct rsnap s0, s_jmp, s_jz_taken, s_jz_skip;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* jmp */
  CHECK(emu->x86.R_EIP == CODE_BASE + 4);
  snap_regs(emu, &s_jmp);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* xor ax,ax */
  CHECK(emu->x86.R_FLG & F_ZF);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* jz taken */
  CHECK(emu->x86.R_EIP == CODE_BASE + 10);
  snap_regs(emu, &s_jz_taken);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* or al,1 */
  CHECK(!(emu->x86.R_FLG & F_ZF));

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* jz not taken */
  CHECK(emu->x86.R_EIP == CODE_BASE + 14);
  snap_regs(emu, &s_jz_skip);

  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }

  /* replay lands on the same branch outcomes */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s_jmp));
  }
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s_jz_taken));
  }
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s_jz_skip));
  }

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* 32 bit near call/ret and a loop. */
static void case_call32_and_loop(void)
{
  /*
   * mov ecx,3       b9 03 00 00 00
   * l: loop l       e2 fe
   * mov eax,1       b8 01 00 00 00
   * nop             90
   * call f          e8 00 00 00 00
   * f: ret          c3
   */
  const unsigned char code[] = {
    0xb9, 0x03, 0x00, 0x00, 0x00,
    0xe2, 0xfe,
    0xb8, 0x01, 0x00, 0x00, 0x00,
    0x90,
    0xe8, 0x00, 0x00, 0x00, 0x00,
    0xc3
  };
  x86emu_t *emu = new_emu(1);
  struct rsnap s0, send;

  load_code(emu, code, sizeof code);
  enable_or_die(emu);
  snap_regs(emu, &s0);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* mov ecx,3 */
  CHECK(emu->x86.R_ECX == 3);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* loop */
  CHECK(emu->x86.R_ECX == 2);
  CHECK(emu->x86.R_EIP == CODE_BASE + 5);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_ECX == 1);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_ECX == 0);
  CHECK(emu->x86.R_EIP == CODE_BASE + 7);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* mov eax,1 */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* nop */
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* call */
  CHECK(emu->x86.R_EIP == CODE_BASE + 18);
  CHECK(emu->x86.R_ESP == 0x7ffc);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);	/* ret */
  CHECK(emu->x86.R_ESP == 0x8000);
  CHECK(emu->x86.R_EIP == CODE_BASE + 18);

  snap_regs(emu, &send);

  while(x86emu_history_back(emu) == X86EMU_HIST_OK) { }
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &s0));
  }
  replay_n(emu, 8);
  {
    struct rsnap now;
    snap_regs(emu, &now);
    CHECK(same_snap(&now, &send));
  }

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

/* Editing a general register at a boundary after back starts a new branch;
 * the old future is gone and cannot be restored. */
static void case_branch_after_edit(void)
{
  const unsigned char code[] = {
    0xb8, 0x01, 0x00,		/* mov ax,1 */
    0x05, 0x01, 0x00		/* add ax,1 */
  };
  x86emu_t *emu = new_emu(0);

  load_code(emu, code, sizeof code);
  enable_or_die(emu);

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 1);
  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 2);

  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 1);

  emu->x86.R_AX = 0x100;	/* boundary register edit: new branch */

  CHECK(x86emu_history_step(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 0x101);

  /* undoing the new branch returns the edited boundary state */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 0x100);

  /* then the first step's preimage is still the original state */
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_OK);
  CHECK(emu->x86.R_AX == 0);
  CHECK(x86emu_history_back(emu) == X86EMU_HIST_EMPTY);

  x86emu_history_disable(emu);
  x86emu_done(emu);
}

void register_contract(void)
{
  contract_add("instructions", "arith16", case_arith16);
  contract_add("instructions", "arith32", case_arith32);
  contract_add("instructions", "stack16", case_stack16);
  contract_add("instructions", "string_ops", case_string_ops);
  contract_add("instructions", "hlt", case_hlt);
  contract_add("instructions", "two_byte_setcc", case_two_byte_setcc);
  contract_add("instructions", "plain_run_unchanged", case_plain_run_unchanged);

  contract_add("memory", "rep_cross_page_fail", case_rep_cross_page_fail);
  contract_add("memory", "external_alias", case_external_alias);
  contract_add("memory", "rep_overlap", case_rep_overlap);
  contract_add("memory", "sparse_page", case_sparse_page);
  contract_add("memory", "stats_sparse_preimages", case_stats_sparse_preimages);
  contract_add("memory", "invalidation", case_invalidation);

  contract_add("barriers", "no_host_side_effects", case_barrier_no_host_side_effects);
  contract_add("barriers", "enable_rejects_handlers", case_enable_rejects_handlers);
  contract_add("barriers", "peek_side_effect_free", case_peek_side_effect_free);

  contract_add("branching", "jumps16", case_jumps16);
  contract_add("branching", "call32_and_loop", case_call32_and_loop);
  contract_add("branching", "branch_after_edit", case_branch_after_edit);
}
