/*
 * tests/irq_replay.c - in-memory replay regression suite for the
 * schedulable external maskable IRQ extension of libx86emu.
 *
 * The replay routine below builds a real 16-bit real-mode environment in
 * emulator memory: code, source/destination buffers, the IVT and a small
 * recorder IVT handler (hand-assembled x86 code at 0x4000) that writes a
 * record of (vector, remaining CX/SI/DI, pushed return CS:IP, flags and
 * a snapshot of the target buffer) into a record area at 0x5000.  Every
 * scheduled event is delivered by the production loop through the real
 * IVT / push / IRET path; the C interrupt callback only mirrors delivery
 * order and writes the vector scratch cell the recorder reads.
 *
 * Groups (see task_support/driver.c): queue, windows, rep, lifecycle.
 * This file exports task_cases / task_case_count and does not define main.
 */

#include "../task_support/check.h"
#include "x86emu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*----------------------------- memory layout ----------------------------*/

#define CODE_AT		0x1000u
#define SRC_AT		0x2000u
#define DST_AT		0x3000u
#define STUB_AT		0x4000u	/* recorder IVT handler, CS=0 */
#define REC_AREA	0x5000u	/* u16 count at 0x5000, records at 0x5002 */
#define CTRL_AT		0x5100u	/* +0 snap addr, +2 snap len, +4 vector scratch */
#define PLAIN_IH	0x4100u	/* tiny mov al,0x5a; iret handler for soft INT test */

#define REC_SIZE	32u
#define MAX_RECS	24
#define MAX_CB		64
#define MAX_EV		32
#define MAX_BUD		8

/* Record layout written by the recorder stub (32 bytes). */
struct rec {
  unsigned magic;
  unsigned vector;
  unsigned cx;
  unsigned si;
  unsigned di;
  unsigned ret_ip;
  unsigned ret_cs;
  unsigned flags;
  unsigned char snap[8];
};

struct cb_entry {
  unsigned vec;
  unsigned type;
  u64 id;
  u64 clock;
  unsigned cx;
};

struct env {
  x86emu_t *e;
  struct rec recs[MAX_RECS];
  unsigned nrec;
  struct cb_entry cb[MAX_CB];
  unsigned cb_n;
  int stop_in_cb;	/* callback calls x86emu_stop() */
  int cb_skip;		/* callback returns 1 (library skips IVT entry) */
  unsigned last_rs;	/* most recent x86emu_irq_run() reason */
};

/*--------------------------- recorder stub code -------------------------*/

/*
 * Recorder ISR at 0x0000:0x4000.  Entry stack (16-bit frame pushed by
 * x86emu_irq_dispatch): [sp]=return IP, [sp+2]=return CS, [sp+4]=FLAGS.
 * The stub saves all registers, builds one 32-byte record at
 * REC_AREA+2+rec_n*32, snapshots snap_len bytes from [CTRL+0] using a
 * REP MOVSB, bumps rec_n, restores registers and executes IRET.
 *
 * 16-bit ModRM note: [BX+disp8] is mod=01 rm=111 (ModRM 0x47/0x7f
 * depending on reg); rm=011 is [BP+DI].  Segment ops: push ES=06,
 * push DS=1e, pop DS=1f, pop ES=07.
 *
 * Stack frame after the nine pushes and `mov bp,sp` (BP = entrySP-18):
 *   [bp+12]=saved CX, [bp+8]=saved SI, [bp+6]=saved DI,
 *   [bp+18]=return IP, [bp+20]=return CS, [bp+22]=FLAGS.
 */
static const unsigned char REC_STUB[] = {
  0x50,				/* push ax */
  0x53,				/* push bx */
  0x51,				/* push cx */
  0x52,				/* push dx */
  0x56,				/* push si */
  0x57,				/* push di */
  0x55,				/* push bp */
  0x06,				/* push es */
  0x1e,				/* push ds */
  0x89, 0xe5,			/* mov bp, sp */
  0x31, 0xc0,			/* xor ax, ax */
  0x8e, 0xd8,			/* mov ds, ax */
  0x8e, 0xc0,			/* mov es, ax */
  0xa1, 0x00, 0x50,		/* mov ax, [0x5000] (rec_n) */
  0x89, 0xc3,			/* mov bx, ax */
  0xc1, 0xe3, 0x05,		/* shl bx, 5 */
  0x81, 0xc3, 0x02, 0x50,	/* add bx, 0x5002 */
  0xc7, 0x47, 0x00, 0x49, 0x52,/* mov word [bx+0], 0x5249 ('IR') */
  0xa1, 0x04, 0x51,		/* mov ax, [0x5104] (vector scratch) */
  0x89, 0x47, 0x02,		/* mov [bx+2], ax */
  0x8b, 0x46, 0x0c,		/* mov ax, [bp+12] (saved CX) */
  0x89, 0x47, 0x04,		/* mov [bx+4], ax */
  0x8b, 0x46, 0x08,		/* mov ax, [bp+8] (saved SI) */
  0x89, 0x47, 0x06,		/* mov [bx+6], ax */
  0x8b, 0x46, 0x06,		/* mov ax, [bp+6] (saved DI) */
  0x89, 0x47, 0x08,		/* mov [bx+8], ax */
  0x8b, 0x46, 0x12,		/* mov ax, [bp+18] (return IP) */
  0x89, 0x47, 0x0a,		/* mov [bx+10], ax */
  0x8b, 0x46, 0x14,		/* mov ax, [bp+20] (return CS) */
  0x89, 0x47, 0x0c,		/* mov [bx+12], ax */
  0x8b, 0x46, 0x16,		/* mov ax, [bp+22] (FLAGS) */
  0x89, 0x47, 0x0e,		/* mov [bx+14], ax */
  0x8b, 0x36, 0x00, 0x51,	/* mov si, [0x5100] (snap addr) */
  0x8b, 0x0e, 0x02, 0x51,	/* mov cx, [0x5102] (snap len) */
  0x89, 0xdf,			/* mov di, bx */
  0x83, 0xc7, 0x10,		/* add di, 16 (snapshot after header) */
  0xfc,				/* cld */
  0xf3, 0xa4,			/* rep movsb */
  0xff, 0x06, 0x00, 0x50,	/* inc word [0x5000] */
  0x1f,				/* pop ds */
  0x07,				/* pop es */
  0x5d,				/* pop bp */
  0x5f,				/* pop di */
  0x5e,				/* pop si */
  0x5a,				/* pop dx */
  0x59,				/* pop cx */
  0x5b,				/* pop bx */
  0x58,				/* pop ax */
  0xcf				/* iret */
};

static int irq_callback(x86emu_t *e, u8 num, unsigned type)
{
  struct env *env = (struct env *) e->_private;

  (void) type;

  if(env && env->cb_n < MAX_CB) {
    struct cb_entry *c = &env->cb[env->cb_n++];
    c->vec = num;
    c->type = type;
    c->id = x86emu_irq_last_id(e);
    c->clock = x86emu_irq_clock(e);
    c->cx = e->x86.R_CX;
  }

  /* Tell the recorder stub which vector it is recording. */
  x86emu_write_word(e, CTRL_AT + 4, num);

  if(env && env->stop_in_cb) x86emu_stop(e);

  return env && env->cb_skip ? 1 : 0;
}

/*------------------------------- helpers --------------------------------*/

static void put_bytes(x86emu_t *e, unsigned at, const unsigned char *p, unsigned n)
{
  unsigned i;
  for(i = 0; i < n; i++) x86emu_write_byte(e, at + i, p[i]);
}

static void put_word(x86emu_t *e, unsigned at, u16 v)
{
  x86emu_write_word(e, at, v);
}

static unsigned get_word(x86emu_t *e, unsigned at)
{
  return x86emu_read_word(e, at);
}

static void ivt_install(x86emu_t *e, unsigned vec, u16 off, u16 cs)
{
  put_word(e, vec * 4u, off);
  put_word(e, vec * 4u + 2u, cs);
}

/* Create an emulator with the recorder IVT handler installed for every
 * vector in vecs (all point at the shared stub at 0:STUB_AT). */
static struct env *env_new(const unsigned *vecs, unsigned nvec)
{
  struct env *env = calloc(1, sizeof *env);
  x86emu_t *e;
  unsigned i;

  if(!env) return NULL;

  e = x86emu_new(X86EMU_PERM_RWX, 0);
  env->e = e;
  e->_private = env;

  x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);

  e->x86.R_EIP = CODE_AT;
  e->x86.R_SP = 0x8000;

  x86emu_set_intr_handler(e, irq_callback);

  put_bytes(e, STUB_AT, REC_STUB, sizeof REC_STUB);
  for(i = 0; i < nvec; i++) ivt_install(e, vecs[i], STUB_AT & 0xffff, 0);

  put_word(e, REC_AREA, 0);
  put_word(e, CTRL_AT + 0, DST_AT);	/* snapshot address */
  put_word(e, CTRL_AT + 2, 8);		/* snapshot length */
  put_word(e, CTRL_AT + 4, 0);

  if(x86emu_irq_enable(e) != X86EMU_IRQ_OK) {
    x86emu_done(e);
    free(env);
    return NULL;
  }

  return env;
}

static void env_free(struct env *env)
{
  if(env) {
    x86emu_done(env->e);
    free(env);
  }
}

static void env_collect(struct env *env)
{
  x86emu_t *e = env->e;
  unsigned n = get_word(e, REC_AREA);
  unsigned i, k;

  if(n > MAX_RECS) n = MAX_RECS;
  env->nrec = n;

  for(i = 0; i < n; i++) {
    unsigned b = REC_AREA + 2 + i * REC_SIZE;
    struct rec *r = &env->recs[i];
    r->magic   = get_word(e, b + 0);
    r->vector  = get_word(e, b + 2);
    r->cx      = get_word(e, b + 4);
    r->si      = get_word(e, b + 6);
    r->di      = get_word(e, b + 8);
    r->ret_ip  = get_word(e, b + 10);
    r->ret_cs  = get_word(e, b + 12);
    r->flags   = get_word(e, b + 14);
    for(k = 0; k < 8; k++) r->snap[k] = x86emu_read_byte(e, b + 16 + k);
  }
}

static int add_events(struct env *env, const x86emu_irq_event_t *ev, unsigned n)
{
  unsigned i;
  for(i = 0; i < n; i++) {
    if(x86emu_irq_queue_add(env->e, &ev[i]) != X86EMU_IRQ_OK) return 0;
  }
  return 1;
}

static void load_copy_pattern(x86emu_t *e)
{
  static const unsigned char src[4] = { 0x41, 0x42, 0x43, 0x44 };
  unsigned i;
  put_bytes(e, SRC_AT, src, sizeof src);
  for(i = 0; i < 4; i++) x86emu_write_byte(e, DST_AT + i, 0x00);
}

/* The canonical minimal replay: IF=1, CX=4 REP MOVSB, event due=2.
 * Returns the env with collected records; caller frees. */
static struct env *replay_canonical(void)
{
  static const unsigned vecs[] = { 0x30 };
  static const unsigned char prog[] = { 0xf3, 0xa4, 0xf4 }; /* rep movsb; hlt */
  static const x86emu_irq_event_t ev[] = { { 2, 7, 0x30 } };
  struct env *env = env_new(vecs, 1);

  if(!env) return NULL;
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(env->e);
  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  if(!add_events(env, ev, 1)) { env_free(env); return NULL; }

  env->last_rs = x86emu_irq_run(env->e, 20000);
  env_collect(env);

  return env;
}

/*=============================== queue group ============================*/

static int case_queue_order_and_once(void)
{
  static const unsigned vecs[] = { 0x30, 0x31, 0x32 };
  /* 8 NOPs then HLT; the heavy recorder handlers count too, but queue
   * ordering is by (due, enqueue order). */
  static const unsigned char prog[] = {
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90, 0xf4
  };
  static const x86emu_irq_event_t ev[] = {
    { 1, 101, 0x30 },
    { 1, 102, 0x31 },	/* same due: enqueue order wins */
    { 4, 103, 0x32 }
  };
  struct env *env = env_new(vecs, 3);
  unsigned rs;
  unsigned i;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 3));

  TASK_CHECK(x86emu_irq_queued(env->e) == 3);
  TASK_CHECK(x86emu_irq_clock(env->e) == 0);

  rs = x86emu_irq_run(env->e, 100000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);

  env_collect(env);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 3);
  TASK_CHECK(x86emu_irq_queued(env->e) == 0);
  TASK_CHECK(env->nrec == 3);

  /* C callback delivery order: ids 101, 102, 103 and vectors match. */
  TASK_CHECK(env->cb_n == 3);
  TASK_CHECK(env->cb[0].id == 101 && env->cb[0].vec == 0x30);
  TASK_CHECK(env->cb[1].id == 102 && env->cb[1].vec == 0x31);
  TASK_CHECK(env->cb[2].id == 103 && env->cb[2].vec == 0x32);

  /* The IVT handler records the same order via the vector scratch cell. */
  for(i = 0; i < env->nrec; i++) {
    TASK_CHECK(env->recs[i].magic == 0x5249);
    TASK_CHECK(env->recs[i].vector == ev[i].vector);
  }
  /* Same-due pair both return to the NOP stream (no REP involved). */
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 1);
  TASK_CHECK(env->recs[1].ret_ip == CODE_AT + 1);

  printf("QUEUE order: cb ids=%llu,%llu,%llu rec vectors=%02x,%02x,%02x\n",
    (unsigned long long)env->cb[0].id, (unsigned long long)env->cb[1].id,
    (unsigned long long)env->cb[2].id,
    env->recs[0].vector, env->recs[1].vector, env->recs[2].vector);

  env_free(env);
  return 0;
}

static int case_queue_invalid_and_dup(void)
{
  x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
  x86emu_irq_event_t ev = { 3, 1, 0x30 };

  TASK_CHECK(x86emu_irq_add(NULL, 1, 0x30, 1) == X86EMU_IRQ_EINVAL);
  TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);

  /* Bad vector: rejected, nothing enqueued. */
  TASK_CHECK(x86emu_irq_add(e, 1, 0x100, 1) == X86EMU_IRQ_EINVAL);
  TASK_CHECK(x86emu_irq_queue_add(e, NULL) == X86EMU_IRQ_EINVAL);
  TASK_CHECK(x86emu_irq_queued(e) == 0);

  /* First event copies in; mutating the caller struct afterwards does
   * not touch the queue. */
  TASK_CHECK(x86emu_irq_queue_add(e, &ev) == X86EMU_IRQ_OK);
  ev.due = 999; ev.vector = 0x31; ev.id = 2;
  TASK_CHECK(x86emu_irq_queued(e) == 1);

  /* Duplicate id rejected without partial enqueue. */
  TASK_CHECK(x86emu_irq_add(e, 5, 0x32, 1) == X86EMU_IRQ_DUP_ID);
  TASK_CHECK(x86emu_irq_queued(e) == 1);

  /* Distinct ids / many events fine. */
  TASK_CHECK(x86emu_irq_add(e, 6, 0x33, 2) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_add(e, 7, 0x34, 3) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_queued(e) == 3);

  TASK_CHECK(x86emu_done(e) == NULL);
  return 0;
}

static int case_queue_protected_rejected(void)
{
  x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);

  /* Protected mode is outside the promised real-mode protocol. */
  e->x86.R_CR0 |= 1;
  TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_UNSUPPORTED);
  TASK_CHECK(e->irq == NULL);
  TASK_CHECK(x86emu_irq_add(e, 1, 0x30, 1) == X86EMU_IRQ_UNSUPPORTED);
  TASK_CHECK(x86emu_irq_run(e, 10) == X86EMU_IRQ_R_UNSUPPORTED);
  TASK_CHECK(x86emu_irq_queued(e) == 0);

  TASK_CHECK(x86emu_done(e) == NULL);
  return 0;
}

static int case_queue_if0_pending(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* NOP; HLT ; HLT (second HLT is the wake resume point) */
  static const unsigned char prog[] = { 0x90, 0xf4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 0, 55, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  /* IF stays clear: the event must stay pending. */
  env->e->x86.R_FLG &= ~FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 1000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);
  TASK_CHECK(x86emu_irq_queued(env->e) == 1);
  TASK_CHECK((env->e->x86.R_FLG & FB_IF) == 0);	/* not forced */
  TASK_CHECK(env->e->x86.R_IP == CODE_AT + 2);	/* past first HLT */

  /* Caller now allows interrupts and appends budget; the parked HLT
   * wake path delivers the already-due event before the second HLT. */
  env->e->x86.R_FLG |= FB_IF;
  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].vector == 0x30);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 2);

  env_free(env);
  return 0;
}

/* Ordinary software INT must keep working alongside the external queue
 * and must not be masked by it; both paths are recorded. */
static int case_queue_soft_int_coexists(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* INT 0x31 (cd 31); HLT */
  static const unsigned char prog[] = { 0xcd, 0x31, 0xf4 };
  static const unsigned char int_ih[] = { 0xb0, 0x5a, 0xcf }; /* mov al,0x5a; iret */
  static const x86emu_irq_event_t ev[] = { { 1, 88, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  ivt_install(env->e, 0x31, PLAIN_IH & 0xffff, 0);
  put_bytes(env->e, PLAIN_IH, int_ih, sizeof int_ih);
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  /* The software INT ran its own IVT handler (AL=0x5a, stats). */
  TASK_CHECK(env->e->x86.R_AL == 0x5a);
  TASK_CHECK(env->e->x86.intr_stats[0x31] == 1);
  /* The queued external IRQ was delivered through the recorder. */
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);
  TASK_CHECK(env->e->x86.intr_stats[0x30] == 1);
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].vector == 0x30);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 2);	/* HLT after INT */
  /* C callback saw the soft INT first, then the scheduled IRQ. */
  TASK_CHECK(env->cb_n == 2);
  TASK_CHECK(env->cb[0].vec == 0x31);
  TASK_CHECK(env->cb[1].vec == 0x30);
  TASK_CHECK(env->cb[1].id == 88);

  printf("QUEUE int+irq: al=%02x cb=[%02x,%02x] rec_vec=%02x\n",
    env->e->x86.R_AL, env->cb[0].vec, env->cb[1].vec, env->recs[0].vector);

  env_free(env);
  return 0;
}

/*============================== windows group ===========================*/

static int case_window_sti_sti(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* STI; STI; NOP; HLT */
  static const unsigned char prog[] = { 0xfb, 0xfb, 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 1, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG &= ~FB_IF;	/* start with IF=0 */
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  /* Delivery is taken before the third instruction (NOP at 0x1002);
   * the pushed return address is that NOP, not the second STI/HLT. */
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 2);
  TASK_CHECK(env->cb_n == 1);
  TASK_CHECK(env->cb[0].clock == 2);	/* two STI commits */
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);

  printf("WINDOW sti;sti: ret=%04x cb_clock=%llu\n",
    env->recs[0].ret_ip, (unsigned long long)env->cb[0].clock);

  env_free(env);
  return 0;
}

static int case_window_mov_ss_isolated(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* MOV SS,AX (8e d0); NOP; HLT */
  static const unsigned char prog[] = { 0x8e, 0xd0, 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 2, 2, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_AX = 0;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  /* MOV SS commit (clk1) arms; NOP commit (clk2) consumes; delivery at
   * the HLT boundary with return = HLT address 0x1003. */
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 3);
  TASK_CHECK(env->cb[0].clock == 2);
  TASK_CHECK(env->e->x86.R_SS == 0);
  TASK_CHECK(env->e->x86.R_SP == 0x8000);

  env_free(env);
  return 0;
}

static int case_window_pop_ss_isolated(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* PUSH AX; POP SS; NOP; HLT (pushed AX=0 becomes the SS selector) */
  static const unsigned char prog[] = { 0x50, 0x17, 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 3, 3, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_AX = 0;
  env->e->x86.R_SP = 0x8000;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  /* PUSH(clk1); POP SS(clk2 arms); NOP(clk3 consumes) -> HLT boundary */
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 3);
  TASK_CHECK(env->cb[0].clock == 3);
  TASK_CHECK(env->e->x86.R_SS == 0);
  TASK_CHECK(env->e->x86.R_SP == 0x8000);	/* push then pop balance */

  env_free(env);
  return 0;
}

static int case_window_mov_ss_chain_rejected(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* MOV SS,AX (8e d0); MOV SS,BX (8e d3: mod=11 reg=010 SS rm=011 BX); HLT */
  static const unsigned char prog[] = { 0x8e, 0xd0, 0x8e, 0xd3, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 4, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_AX = 0x0000;
  env->e->x86.R_BX = 0x3000;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 1000);
  TASK_CHECK(rs == X86EMU_IRQ_R_SS_CHAIN);
  /* The rejected second MOV SS had no side effect: SS is the first
   * load (0), BX untouched, EIP past the rejected instruction's modrm. */
  TASK_CHECK(env->e->x86.R_SS == 0);
  TASK_CHECK(env->e->x86.R_BX == 0x3000);
  TASK_CHECK(env->e->x86.R_EIP == CODE_AT + 4);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);
  TASK_CHECK(x86emu_irq_queued(env->e) == 1);

  printf("WINDOW mov-ss chain rejected ss=%04x eip=%08x reason=%u\n",
    env->e->x86.R_SS, env->e->x86.R_EIP, rs);

  env_free(env);
  return 0;
}

static int case_window_pop_ss_chain_rejected(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* MOV SS,AX (AX=0, opens window); POP SS; HLT */
  static const unsigned char prog[] = { 0x8e, 0xd0, 0x17, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 5, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_AX = 0;
  env->e->x86.R_SP = 0x8000;
  put_word(env->e, 0x8000, 0x4000);	/* would-be POP SS value */
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 1000);
  TASK_CHECK(rs == X86EMU_IRQ_R_SS_CHAIN);
  /* POP SS rejected before its pop: SP/SS unchanged. */
  TASK_CHECK(env->e->x86.R_SS == 0);
  TASK_CHECK(env->e->x86.R_SP == 0x8000);
  TASK_CHECK(get_word(env->e, 0x8000) == 0x4000);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);

  env_free(env);
  return 0;
}

/*================================ rep group =============================*/

static int case_rep_minimal_partial_copy(void)
{
  struct env *env = replay_canonical();
  unsigned i;

  TASK_CHECK(env);
  TASK_CHECK(env->last_rs == X86EMU_IRQ_R_HLT_WAIT);
  /* The IVT recorder saw exactly the required partial state. */
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].magic == 0x5249);
  TASK_CHECK(env->recs[0].vector == 0x30);
  TASK_CHECK(env->recs[0].cx == 2);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 0);	/* REP prefix start */
  TASK_CHECK(env->recs[0].ret_cs == 0);
  TASK_CHECK(env->recs[0].snap[0] == 0x41);
  TASK_CHECK(env->recs[0].snap[1] == 0x42);
  TASK_CHECK(env->recs[0].snap[2] == 0x00);
  TASK_CHECK(env->recs[0].snap[3] == 0x00);

  /* C callback saw the same boundary and logical count 2. */
  TASK_CHECK(env->cb_n == 1);
  TASK_CHECK(env->cb[0].id == 7);
  TASK_CHECK(env->cb[0].clock == 2);
  TASK_CHECK(env->cb[0].cx == 2);

  /* IRET resumed the REP with CX=2: final copy is complete. */
  TASK_CHECK(env->e->x86.R_CX == 0);
  TASK_CHECK(env->e->x86.R_SI == SRC_AT + 4);
  TASK_CHECK(env->e->x86.R_DI == DST_AT + 4);
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(env->e, DST_AT + i) == 0x41 + i);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);

  printf("REP canonical: rec cx=%u ret=%04x snap=%02x %02x %02x %02x final=4 bytes\n",
    env->recs[0].cx, env->recs[0].ret_ip,
    env->recs[0].snap[0], env->recs[0].snap[1],
    env->recs[0].snap[2], env->recs[0].snap[3]);

  env_free(env);
  return 0;
}

/* Build the explicit control program: IF=0; STI; REP MOVSB CX=4; HLT,
 * event due=1.  With a full budget the IRQ is taken at the first REP
 * element boundary (logical count 2) and the recorder sees CX=3 and
 * only the first byte written. */
static struct env *build_sti_control(int recorder)
{
  static const unsigned vecs[] = { 0x30 };
  /* STI(0xfb) at 0x1000; REP MOVSB (f3 a4) at 0x1001; HLT at 0x1003 */
  static const unsigned char prog[] = { 0xfb, 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 9, 0x30 } };
  struct env *env;

  if(recorder) {
    env = env_new(vecs, 1);
  }
  else {
    /* Bare IRET handler environment (used for clock accounting). */
    x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
    env = calloc(1, sizeof *env);
    env->e = e;
    x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);
    e->x86.R_EIP = CODE_AT;
    e->x86.R_SP = 0x8000;
    ivt_install(e, 0x30, PLAIN_IH & 0xffff, 0);
    put_bytes(e, PLAIN_IH, (const unsigned char[]){ 0xcf }, 1);
    if(x86emu_irq_enable(e) != X86EMU_IRQ_OK) { x86emu_done(e); free(env); return NULL; }
  }

  if(!env) return NULL;
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(env->e);
  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG &= ~FB_IF;	/* explicit control starts masked */
  if(!add_events(env, ev, 1)) { env_free(env); return NULL; }
  return env;
}

static int case_rep_sti_control_full(void)
{
  struct env *env = build_sti_control(1);
  unsigned rs;
  unsigned i;

  TASK_CHECK(env);
  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 3);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 1);	/* REP prefix 0x1001 */
  TASK_CHECK(env->recs[0].snap[0] == 0x41);
  for(i = 1; i < 8; i++) TASK_CHECK(env->recs[0].snap[i] == 0);

  TASK_CHECK(env->cb_n == 1);
  TASK_CHECK(env->cb[0].clock == 2);	/* STI + first REP element */
  TASK_CHECK(env->cb[0].cx == 3);

  /* Only the first byte was written at delivery; the run finishes all 4. */
  TASK_CHECK(env->e->x86.R_CX == 0);
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(env->e, DST_AT + i) == 0x41 + i);

  printf("REP sti-control full: rec cx=%u ret=%04x snap0=%02x cb_clock=%llu\n",
    env->recs[0].cx, env->recs[0].ret_ip, env->recs[0].snap[0],
    (unsigned long long)env->cb[0].clock);

  env_free(env);
  return 0;
}

static int case_rep_budget_split_matches_full(void)
{
  struct env *full = build_sti_control(1);
  struct env *split = build_sti_control(1);
  unsigned rs_full, rs_split_last;
  unsigned reasons[MAX_BUD];
  unsigned nreason = 0;
  unsigned i;

  TASK_CHECK(full && split);

  rs_full = x86emu_irq_run(full->e, 100000);
  TASK_CHECK(rs_full == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(full);

  /* Split run: budget 1 (STI) -> BUDGET; budget 1 (first REP element)
   * -> BUDGET with the window cleared and the event now allowed;
   * final chunk delivers at run entry before the second element. */
  reasons[nreason++] = x86emu_irq_run(split->e, 1);
  TASK_CHECK(reasons[0] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(x86emu_irq_clock(split->e) == 1);
  TASK_CHECK(x86emu_irq_delivered(split->e) == 0);

  reasons[nreason++] = x86emu_irq_run(split->e, 1);
  TASK_CHECK(reasons[1] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(x86emu_irq_clock(split->e) == 2);
  TASK_CHECK(x86emu_irq_delivered(split->e) == 0);
  /* First element committed, window remembered cleared across runs. */
  TASK_CHECK(x86emu_read_byte(split->e, DST_AT + 0) == 0x41);
  TASK_CHECK(x86emu_read_byte(split->e, DST_AT + 1) == 0x00);
  TASK_CHECK(split->e->x86.R_CX == 3);

  rs_split_last = x86emu_irq_run(split->e, 100000);
  reasons[nreason++] = rs_split_last;
  TASK_CHECK(rs_split_last == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(split);

  TASK_CHECK(nreason == 3);
  TASK_CHECK(reasons[0] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(reasons[1] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(reasons[2] == X86EMU_IRQ_R_HLT_WAIT);

  /* Delivery records must be identical between the one-shot and split
   * replays: both deliver before the second element with CX=3 and the
   * same REP-start return address and partial buffer snapshot. */
  TASK_CHECK(full->nrec == 1 && split->nrec == 1);
  TASK_CHECK(full->cb_n == 1 && split->cb_n == 1);
  TASK_CHECK(memcmp(&full->recs[0], &split->recs[0], sizeof full->recs[0]) == 0);
  TASK_CHECK(full->cb[0].id == split->cb[0].id);
  TASK_CHECK(full->cb[0].clock == split->cb[0].clock);
  TASK_CHECK(full->cb[0].cx == split->cb[0].cx);

  /* Both replays end with the full four-byte copy. */
  for(i = 0; i < 4; i++) {
    TASK_CHECK(x86emu_read_byte(split->e, DST_AT + i) == 0x41 + i);
    TASK_CHECK(x86emu_read_byte(full->e, DST_AT + i) == 0x41 + i);
  }
  TASK_CHECK(x86emu_irq_delivered(split->e) == 1);

  printf("REP split 1+1+rest reasons=%u,%u,%u records_match=yes\n",
    reasons[0], reasons[1], reasons[2]);

  env_free(full);
  env_free(split);
  return 0;
}

static int case_rep_reverse_overlap(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* STD; REP MOVSB; HLT */
  static const unsigned char prog[] = { 0xfd, 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 3, 11, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs, i;
  static const unsigned char init[8] = { 1, 2, 3, 4, 5, 0, 0, 0 };

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  /* Reverse overlapping copy: src 0x3000..0x3004 -> dst 0x3001..0x3005,
   * DF=1, SI=0x3004, DI=0x3005, CX=5. */
  put_bytes(env->e, DST_AT, init, sizeof init);
  env->e->x86.R_CX = 5;
  env->e->x86.R_SI = DST_AT + 4;
  env->e->x86.R_DI = DST_AT + 5;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  /* Delivery after STD(clk1) + two elements(clk2,3): CX=3 and the
   * pointers have moved backwards by two. */
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 3);
  TASK_CHECK(env->recs[0].si == DST_AT + 2);
  TASK_CHECK(env->recs[0].di == DST_AT + 3);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 1);

  /* Correct backward memmove result: 1,1,2,3,4,5 at 0x3000..0x3005. */
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 0) == 1);
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 1) == 1);
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 2) == 2);
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 3) == 3);
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 4) == 4);
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 5) == 5);
  TASK_CHECK(env->e->x86.R_CX == 0);
  (void)i;

  printf("REP reverse overlap final: %02x %02x %02x %02x %02x %02x\n",
    x86emu_read_byte(env->e, DST_AT), x86emu_read_byte(env->e, DST_AT+1),
    x86emu_read_byte(env->e, DST_AT+2), x86emu_read_byte(env->e, DST_AT+3),
    x86emu_read_byte(env->e, DST_AT+4), x86emu_read_byte(env->e, DST_AT+5));

  env_free(env);
  return 0;
}

static int case_rep_addr32(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* 67 (addr32); F3 A4 (REP MOVSB); F4 */
  static const unsigned char prog[] = { 0x67, 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 2, 12, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs, i;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(env->e);
  env->e->x86.R_ECX = 4;
  env->e->x86.R_ESI = SRC_AT;
  env->e->x86.R_EDI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 2);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT);	/* includes 67 prefix */
  TASK_CHECK(env->e->x86.R_ECX == 0);
  TASK_CHECK(env->e->x86.R_ESI == SRC_AT + 4);
  TASK_CHECK(env->e->x86.R_EDI == DST_AT + 4);
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(env->e, DST_AT + i) == 0x41 + i);

  env_free(env);
  return 0;
}

static int case_rep_data32(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* 66 (data32); F3 A5 (REP MOVSD); F4 : two dwords = 8 bytes */
  static const unsigned char prog[] = { 0x66, 0xf3, 0xa5, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 13, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  put_word(env->e, SRC_AT + 0, 0x1122);
  put_word(env->e, SRC_AT + 2, 0x3344);
  put_word(env->e, SRC_AT + 4, 0x5566);
  put_word(env->e, SRC_AT + 6, 0x7788);
  for(unsigned i = 0; i < 8; i++) x86emu_write_byte(env->e, DST_AT + i, 0);
  env->e->x86.R_CX = 2;	/* 16-bit address size: CX/SI/DI */
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  /* Delivery after the first 4-byte element: CX=1. */
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 1);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT);
  TASK_CHECK(get_word(env->e, DST_AT + 0) == 0x1122);
  TASK_CHECK(get_word(env->e, DST_AT + 2) == 0x3344);
  TASK_CHECK(get_word(env->e, DST_AT + 4) == 0x5566);
  TASK_CHECK(get_word(env->e, DST_AT + 6) == 0x7788);
  TASK_CHECK(env->e->x86.R_CX == 0);
  TASK_CHECK(env->e->x86.R_SI == SRC_AT + 8);
  TASK_CHECK(env->e->x86.R_DI == DST_AT + 8);

  env_free(env);
  return 0;
}

/* Segment override prefix routes the MOVSB source (and the hard-wired ES
 * destination) through the overridden segment; the engine must capture
 * the override across element boundaries. */
static int case_rep_segment_override(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* 26 (ES override); F3 A4 (REP MOVSB); F4 */
  static const unsigned char prog[] = { 0x26, 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 2, 18, 0x30 } };
  static const unsigned char src[4] = { 0x71, 0x72, 0x73, 0x74 };
  struct env *env = env_new(vecs, 1);
  unsigned rs, i;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  /* ES selector 0x2000 -> base 0x20000.  Source ES:SI=0x2000 is linear
   * 0x22000; destination ES:DI=0x3000 is linear 0x23000.  DS stays 0. */
  x86emu_set_seg_register(env->e, env->e->x86.R_ES_SEL, 0x2000);
  put_bytes(env->e, 0x22000, src, sizeof src);
  for(i = 0; i < 4; i++) x86emu_write_byte(env->e, 0x23000 + i, 0x00);
  put_word(env->e, CTRL_AT + 2, 0);	/* recorder snapshot length 0 */

  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = 0x2000;
  env->e->x86.R_DI = 0x3000;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 2);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT);	/* override prefix is at start */
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(env->e, 0x23000 + i) == 0x71 + i);
  /* The DS-relative low destination must be untouched. */
  TASK_CHECK(x86emu_read_byte(env->e, DST_AT + 0) == 0x00);
  TASK_CHECK(env->e->x86.R_CX == 0);
  TASK_CHECK(env->e->x86.R_SI == 0x2004);
  TASK_CHECK(env->e->x86.R_DI == 0x3004);
  TASK_CHECK(env->e->x86.R_ES == 0x2000);	/* stub restored caller ES */

  printf("REP segment-override: es=2000 dest@23000=%02x %02x %02x %02x low3000=%02x\n",
    x86emu_read_byte(env->e, 0x23000), x86emu_read_byte(env->e, 0x23001),
    x86emu_read_byte(env->e, 0x23002), x86emu_read_byte(env->e, 0x23003),
    x86emu_read_byte(env->e, DST_AT));

  env_free(env);
  return 0;
}

static int case_rep_repe_condition_end(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* F3 A6 = REPE CMPSB; F4. First compare mismatches -> REPE stops
   * after one element; the due IRQ is then taken at the following
   * HLT boundary and must return to the instruction after the REP. */
  static const unsigned char prog[] = { 0xf3, 0xa6, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 14, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  x86emu_write_byte(env->e, SRC_AT, 0x10);
  x86emu_write_byte(env->e, DST_AT, 0x20);	/* mismatch */
  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 3);	/* one compare consumed CX */
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 2);	/* HLT, after REP */
  TASK_CHECK((env->e->x86.R_FLG & FB_ZF) == 0);	/* mismatch: ZF clear */
  TASK_CHECK(env->e->x86.R_CX == 3);	/* condition ended the repeat */

  env_free(env);
  return 0;
}

static int case_rep_repne_condition_end(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* F2 A6 = REPNE CMPSB; F4. First compare equal -> ZF=1 stops REPNE
   * after one element. */
  static const unsigned char prog[] = { 0xf2, 0xa6, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 15, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  x86emu_write_byte(env->e, SRC_AT, 0x5a);
  x86emu_write_byte(env->e, DST_AT, 0x5a);	/* equal */
  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 3);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 2);
  TASK_CHECK(env->e->x86.R_FLG & FB_ZF);	/* equal: ZF set */
  TASK_CHECK(env->e->x86.R_CX == 3);

  env_free(env);
  return 0;
}

static int case_rep_zero_count_window(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* STI; REP MOVSB with CX=0 (single no-op commit); HLT */
  static const unsigned char prog[] = { 0xfb, 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 16, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(env->e);
  env->e->x86.R_CX = 0;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG &= ~FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(env->nrec == 1);
  /* The zero-count REP no-op commit (clock 2) consumes the STI window;
   * the callback therefore fires at clock 2 before the HLT commit. */
  TASK_CHECK(env->cb_n == 1);
  TASK_CHECK(env->cb[0].clock == 2);
  TASK_CHECK(env->recs[0].cx == 0);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 3);	/* HLT address */

  env_free(env);
  return 0;
}

/*============================= lifecycle group ==========================*/

struct bare_rec {
  int calls;
  unsigned cx;
  unsigned dest[4];
  u64 clock;
};

static int bare_cb(x86emu_t *e, u8 num, unsigned type)
{
  struct bare_rec *br = (struct bare_rec *) e->_private;
  (void) num; (void) type;
  if(br) {
    unsigned i;
    br->calls++;
    br->cx = e->x86.R_CX;
    br->clock = x86emu_irq_clock(e);
    for(i = 0; i < 4; i++) br->dest[i] = x86emu_read_byte(e, DST_AT + i);
  }
  return 0;
}

/* Exact logical-count accounting with a bare IRET handler:
 * STI-less canonical REP due=2: two REP elements (clk 1,2), delivery
 * (not counted), IRET handler instruction (clk 3), restarted REP two
 * elements (clk 4,5), HLT (clk 6). */
static int case_life_bare_iret_clock(void)
{
  static const unsigned char prog[] = { 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 2, 21, 0x30 } };
  x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
  struct bare_rec br;
  unsigned rs, i;

  memset(&br, 0, sizeof br);
  e->_private = &br;
  x86emu_set_intr_handler(e, bare_cb);
  x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);
  e->x86.R_EIP = CODE_AT;
  e->x86.R_SP = 0x8000;

  put_bytes(e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(e);
  e->x86.R_CX = 4;
  e->x86.R_SI = SRC_AT;
  e->x86.R_DI = DST_AT;
  ivt_install(e, 0x30, PLAIN_IH & 0xffff, 0);
  put_bytes(e, PLAIN_IH, (const unsigned char[]){ 0xcf }, 1); /* iret */

  e->x86.R_FLG |= FB_IF;
  TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_queue_add(e, ev) == X86EMU_IRQ_OK);

  rs = x86emu_irq_run(e, 10000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);

  TASK_CHECK(br.calls == 1);
  TASK_CHECK(br.cx == 2);
  TASK_CHECK(br.clock == 2);
  TASK_CHECK(br.dest[0] == 0x41 && br.dest[1] == 0x42);
  TASK_CHECK(br.dest[2] == 0 && br.dest[3] == 0);
  TASK_CHECK(x86emu_irq_clock(e) == 6);
  TASK_CHECK(x86emu_irq_delivered(e) == 1);
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(e, DST_AT + i) == 0x41 + i);

  printf("LIFE bare-iret clock=%llu (expect 6) handler_cx=%u\n",
    (unsigned long long)x86emu_irq_clock(e), br.cx);

  TASK_CHECK(x86emu_done(e) == NULL);
  return 0;
}

static int case_life_clone_independent(void)
{
  static const unsigned vecs[] = { 0x30, 0x31 };
  static const unsigned char prog[] = { 0x90, 0xf4 };	/* NOP; HLT */
  static const x86emu_irq_event_t ev[] = {
    { 1, 31, 0x30 },
    { 2, 32, 0x31 }
  };
  struct env *env = env_new(vecs, 2);
  x86emu_t *clone;
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 2));

  clone = x86emu_clone(env->e);
  TASK_CHECK(clone != NULL);
  clone->_private = NULL;	/* do not route clone callbacks at env */

  TASK_CHECK(x86emu_irq_queued(env->e) == 2);
  TASK_CHECK(x86emu_irq_queued(clone) == 2);
  TASK_CHECK(x86emu_irq_clock(clone) == 0);

  /* Adding to the clone's queue must not touch the original. */
  TASK_CHECK(x86emu_irq_add(clone, 1, 0x30, 33) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_queued(clone) == 3);
  TASK_CHECK(x86emu_irq_queued(env->e) == 2);

  /* Run the clone: its copied memory/queue are independent. */
  rs = x86emu_irq_run(clone, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  TASK_CHECK(x86emu_irq_delivered(clone) == 3);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);
  TASK_CHECK(x86emu_irq_queued(env->e) == 2);

  /* The original still runs its own queue. */
  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 2);

  TASK_CHECK(x86emu_done(clone) == NULL);
  env_free(env);
  return 0;
}

static int case_life_reset_clears(void)
{
  static const unsigned vecs[] = { 0x30 };
  static const unsigned char prog[] = { 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 1, 41, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 1);	/* budget stops after NOP */
  TASK_CHECK(rs == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(x86emu_irq_clock(env->e) == 1);
  TASK_CHECK(x86emu_irq_queued(env->e) == 1);

  x86emu_reset(env->e);
  TASK_CHECK(x86emu_irq_clock(env->e) == 0);
  TASK_CHECK(x86emu_irq_queued(env->e) == 0);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);
  TASK_CHECK(x86emu_irq_last_reason(env->e) == 0);

  /* Queue object survives reset and is usable again. */
  TASK_CHECK(x86emu_irq_add(env->e, 0, 0x30, 42) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_queued(env->e) == 1);

  env_free(env);
  return 0;
}

static int case_life_hlt_wait_and_wake(void)
{
  static const unsigned vecs[] = { 0x30 };
  /* Two HLTs: first parks with no event; after adding a future event a
   * fresh run wakes and resumes at the second HLT. */
  static const unsigned char prog[] = { 0xf4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 5, 51, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG |= FB_IF;

  rs = x86emu_irq_run(env->e, 1000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  TASK_CHECK(x86emu_irq_queued(env->e) == 0);
  TASK_CHECK(env->e->x86.R_IP == CODE_AT + 1);

  TASK_CHECK(x86emu_irq_queue_add(env->e, ev) == X86EMU_IRQ_OK);
  rs = x86emu_irq_run(env->e, 20000);
  TASK_CHECK(rs == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT + 1);	/* second HLT */
  TASK_CHECK(x86emu_irq_clock(env->e) >= 5);	/* count advanced to due */

  printf("LIFE hlt wake: rec ret=%04x clock=%llu\n",
    env->recs[0].ret_ip, (unsigned long long)x86emu_irq_clock(env->e));

  env_free(env);
  return 0;
}

static int code_stop_handler(x86emu_t *e)
{
  x86emu_stop(e);
  return 0;
}

static int case_life_explicit_stop_code(void)
{
  x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
  static const unsigned char prog[] = { 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 9, 61, 0x30 } };

  TASK_CHECK(e);
  x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);
  e->x86.R_EIP = CODE_AT;
  e->x86.R_SP = 0x8000;
  put_bytes(e, CODE_AT, prog, sizeof prog);
  e->x86.R_FLG |= FB_IF;
  x86emu_set_code_handler(e, code_stop_handler);
  TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
  TASK_CHECK(x86emu_irq_queue_add(e, ev) == X86EMU_IRQ_OK);

  /* The code hook stops before any unit commits; a pending event must
   * not be auto-delivered by HLT wake logic. */
  TASK_CHECK(x86emu_irq_run(e, 1000) == X86EMU_IRQ_R_STOP);
  TASK_CHECK(x86emu_irq_delivered(e) == 0);
  TASK_CHECK(x86emu_irq_queued(e) == 1);
  TASK_CHECK(e->x86.R_EIP == CODE_AT);

  TASK_CHECK(x86emu_done(e) == NULL);
  return 0;
}

static int case_life_stop_from_callback(void)
{
  static const unsigned vecs[] = { 0x30 };
  static const unsigned char prog[] = { 0x90, 0x90, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 0, 62, 0x30 } };
  struct env *env = env_new(vecs, 1);
  unsigned rs;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  env->e->x86.R_FLG |= FB_IF;
  env->stop_in_cb = 1;
  env->cb_skip = 1;	/* callback claims the interrupt; stop requested */
  TASK_CHECK(add_events(env, ev, 1));

  rs = x86emu_irq_run(env->e, 1000);
  TASK_CHECK(rs == X86EMU_IRQ_R_STOP);
  /* The event was removed/delivered once before the callback stop. */
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);
  TASK_CHECK(x86emu_irq_queued(env->e) == 0);

  env_free(env);
  return 0;
}

static int case_life_budget_continuation(void)
{
  static const unsigned vecs[] = { 0x30 };
  static const unsigned char prog[] = { 0xf3, 0xa4, 0xf4 };
  static const x86emu_irq_event_t ev[] = { { 2, 71, 0x30 } };
  static const u64 chunks[] = { 2, 1, 100000 };
  struct env *env = env_new(vecs, 1);
  unsigned reasons[MAX_BUD];
  unsigned n = 0, i;

  TASK_CHECK(env);
  put_bytes(env->e, CODE_AT, prog, sizeof prog);
  load_copy_pattern(env->e);
  env->e->x86.R_CX = 4;
  env->e->x86.R_SI = SRC_AT;
  env->e->x86.R_DI = DST_AT;
  env->e->x86.R_FLG |= FB_IF;
  TASK_CHECK(add_events(env, ev, 1));

  /* Run 1: two REP elements then budget exhausted mid-REP. */
  reasons[n++] = x86emu_irq_run(env->e, chunks[0]);
  TASK_CHECK(reasons[0] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(env->e->x86.R_CX == 2);
  TASK_CHECK(x86emu_irq_clock(env->e) == 2);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 0);

  /* Run 2: entry poll delivers the allowed due event (REP-start frame);
   * the single budget unit is spent on the first recorder instruction. */
  reasons[n++] = x86emu_irq_run(env->e, chunks[1]);
  TASK_CHECK(reasons[1] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(x86emu_irq_delivered(env->e) == 1);
  TASK_CHECK(env->e->x86.R_EIP == STUB_AT + 1);	/* one stub insn done */

  /* Run 3: finish recorder, IRET, remaining REP elements and HLT. */
  reasons[n++] = x86emu_irq_run(env->e, chunks[2]);
  TASK_CHECK(reasons[2] == X86EMU_IRQ_R_HLT_WAIT);
  env_collect(env);

  TASK_CHECK(n == 3);
  TASK_CHECK(env->nrec == 1);
  TASK_CHECK(env->recs[0].cx == 2);
  TASK_CHECK(env->recs[0].ret_ip == CODE_AT);
  TASK_CHECK(env->recs[0].snap[0] == 0x41);
  TASK_CHECK(env->recs[0].snap[1] == 0x42);
  TASK_CHECK(env->e->x86.R_CX == 0);
  for(i = 0; i < 4; i++)
    TASK_CHECK(x86emu_read_byte(env->e, DST_AT + i) == 0x41 + i);

  printf("LIFE budget continue reasons=%u,%u,%u rec_cx=%u final=4\n",
    reasons[0], reasons[1], reasons[2], env->recs[0].cx);

  env_free(env);
  return 0;
}

/* Pure budget splitting of a long REP with no IRQ: each chunk suspends
 * mid-REP and the next run resumes the element engine through the
 * loop-top REP-continuation (IRQ_TOP_TAIL) path. */
static int case_life_rep_budget_resume(void)
{
  static const unsigned char prog[] = { 0xf3, 0xa4, 0xf4 };
  static const u64 chunks[] = { 2, 2, 100000 };
  unsigned char src[6] = { 0x61, 0x62, 0x63, 0x64, 0x65, 0x66 };
  x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
  unsigned reasons[4] = { 0, 0, 0, 0 };
  unsigned i;

  TASK_CHECK(e);
  x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
  x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);
  e->x86.R_EIP = CODE_AT;
  e->x86.R_SP = 0x8000;
  put_bytes(e, CODE_AT, prog, sizeof prog);
  put_bytes(e, SRC_AT, src, sizeof src);
  for(i = 0; i < 6; i++) x86emu_write_byte(e, DST_AT + i, 0);
  e->x86.R_CX = 6;
  e->x86.R_SI = SRC_AT;
  e->x86.R_DI = DST_AT;
  TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);

  reasons[0] = x86emu_irq_run(e, chunks[0]);
  TASK_CHECK(reasons[0] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(e->x86.R_CX == 4);
  TASK_CHECK(x86emu_irq_clock(e) == 2);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 0) == 0x61);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 1) == 0x62);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 2) == 0x00);

  reasons[1] = x86emu_irq_run(e, chunks[1]);
  TASK_CHECK(reasons[1] == X86EMU_IRQ_R_BUDGET);
  TASK_CHECK(e->x86.R_CX == 2);
  TASK_CHECK(x86emu_irq_clock(e) == 4);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 2) == 0x63);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 3) == 0x64);
  TASK_CHECK(x86emu_read_byte(e, DST_AT + 4) == 0x00);

  reasons[2] = x86emu_irq_run(e, chunks[2]);
  TASK_CHECK(reasons[2] == X86EMU_IRQ_R_HLT_WAIT);
  TASK_CHECK(e->x86.R_CX == 0);
  TASK_CHECK(e->x86.R_SI == SRC_AT + 6);
  TASK_CHECK(e->x86.R_DI == DST_AT + 6);
  for(i = 0; i < 6; i++)
    TASK_CHECK(x86emu_read_byte(e, DST_AT + i) == 0x61 + i);
  TASK_CHECK(x86emu_irq_delivered(e) == 0);

  printf("LIFE rep budget-resume reasons=%u,%u,%u cx=0 bytes=6\n",
    reasons[0], reasons[1], reasons[2]);

  TASK_CHECK(x86emu_done(e) == NULL);
  return 0;
}

/*------------------------------- case table -----------------------------*/

const struct task_case task_cases[] = {
  /* queue */
  { "queue", "order_due_then_enqueue",		case_queue_order_and_once },
  { "queue", "invalid_dup_and_copyin",		case_queue_invalid_and_dup },
  { "queue", "protected_mode_unsupported",	case_queue_protected_rejected },
  { "queue", "if0_keeps_pending",		case_queue_if0_pending },
  { "queue", "soft_int_coexists",		case_queue_soft_int_coexists },

  /* windows */
  { "windows", "sti_sti_no_new_window",		case_window_sti_sti },
  { "windows", "isolated_mov_ss_window",	case_window_mov_ss_isolated },
  { "windows", "isolated_pop_ss_window",	case_window_pop_ss_isolated },
  { "windows", "chained_mov_ss_rejected",	case_window_mov_ss_chain_rejected },
  { "windows", "chained_pop_ss_rejected",	case_window_pop_ss_chain_rejected },

  /* rep */
  { "rep", "canonical_due2_partial_copy",	case_rep_minimal_partial_copy },
  { "rep", "sti_control_first_element",		case_rep_sti_control_full },
  { "rep", "budget_split_matches_full",		case_rep_budget_split_matches_full },
  { "rep", "reverse_overlap_copy",		case_rep_reverse_overlap },
  { "rep", "addr32_prefix",			case_rep_addr32 },
  { "rep", "data32_dword",			case_rep_data32 },
  { "rep", "segment_override",			case_rep_segment_override },
  { "rep", "repe_condition_end_return",	case_rep_repe_condition_end },
  { "rep", "repne_condition_end_return",	case_rep_repne_condition_end },
  { "rep", "zero_count_consumes_window",	case_rep_zero_count_window },

  /* lifecycle */
  { "lifecycle", "clone_queue_independent",	case_life_clone_independent },
  { "lifecycle", "reset_clears_state",		case_life_reset_clears },
  { "lifecycle", "hlt_wait_then_wake",		case_life_hlt_wait_and_wake },
  { "lifecycle", "explicit_stop_code_hook",	case_life_explicit_stop_code },
  { "lifecycle", "stop_from_irq_callback",	case_life_stop_from_callback },
  { "lifecycle", "budget_continuation",		case_life_budget_continuation },
  { "lifecycle", "rep_budget_resume",		case_life_rep_budget_resume },
  { "lifecycle", "bare_iret_logical_clock",	case_life_bare_iret_clock },
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
