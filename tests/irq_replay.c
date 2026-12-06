/****************************************************************************
*
* In-memory replay regression suite for schedulable external IRQ support
* in libx86emu (real mode).
*
* Every case runs the real execution loop and the real IVT/PUSH/IRET
* path: a small recorder ISR is assembled into emulated memory and the
* C replay routine reads the records it wrote (remaining count, return
* CS:IP, destination snapshot).  No Python, no network, no host-side
* faking of EIP.
*
* Build/run:  bash task_support/run.sh target
*
****************************************************************************/

#include "x86emu.h"
#include "../task_support/check.h"

#include <stdio.h>
#include <string.h>

/*----------------------------- Memory layout -----------------------------*/

#define TR_CODE_AT      0x1000u
#define TR_SRC_ADDR     0x2000u
#define TR_DST_ADDR     0x3000u
#define TR_HAND_BASE    0x4000u
#define TR_HAND_STRIDE  0x200u
#define TR_REC_BASE     0x5000u
#define TR_REC_STRIDE   0x100u
#define TR_SP_INIT      0x8000u
#define TR_ORDER_MAX    64
#define TR_REC_MAX      8

/* Record block offsets written by the recorder ISR. */
#define REC_CX          0x00
#define REC_RETIP       0x02
#define REC_RETCS       0x04
#define REC_FLAGS       0x06
#define REC_VECTOR      0x08
#define REC_HITS        0x0a
#define REC_SNAP        0x10

/*------------------------------ Result types ------------------------------*/

struct irq_order_item {
    unsigned vector;
    unsigned type;
    u64 count;
};

struct irq_rec {
    unsigned installed;
    unsigned hits;
    u16 cx, ret_ip, ret_cs, flags, vec;
    u8 snap[16];
};

struct irq_regs_snap {
    u32 eax, ecx, edx, ebx, esp, ebp, esi, edi, eip, eflg;
    u16 cs, ss, ds, es;
};

struct irq_replay_result {
    int setup_rc;
    unsigned reasons[8];
    x86emu_irq_info_t info[8];
    size_t nruns;
    struct irq_order_item order[TR_ORDER_MAX];
    size_t order_n;
    struct irq_rec rec[TR_REC_MAX];
    unsigned intr_stats[0x100];
    struct irq_regs_snap regs;
    u8 mem[128];
    unsigned mem_addr;
    size_t mem_len;
    u64 count, delivered;
    size_t pending;
};

struct irq_replay_spec {
    unsigned code_at;
    const u8 *code;
    size_t code_len;

    u32 eip, esp, eax, ecx, edx, ebx, ebp, esi, edi, flags;
    u16 cs, ss, ds, es;

    unsigned src_addr;
    const u8 *src;
    size_t src_len;

    unsigned dst_addr;
    u8 dst_fill;
    size_t dst_len;

    unsigned snap_addr;

    const x86emu_irq_event_t *events;
    size_t nevents;

    const u64 *budgets;
    size_t nbudgets;

    size_t rec_slots;

    void (*setup)(x86emu_t *e, void *arg);
    void *setup_arg;

    void (*after_run)(x86emu_t *e, size_t run_idx, void *arg);
    void *after_arg;

    unsigned mem_dump_addr;
    size_t mem_dump_len;
};

/*--------------------------- Low level helpers ----------------------------*/

static x86emu_t *tr_fresh(void)
{
    x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);

    if(!e) return NULL;

    x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);

    e->x86.R_EIP = TR_CODE_AT;
    e->x86.R_SP = TR_SP_INIT;
    e->max_instr = 0;

    return e;
}

static void tr_load(x86emu_t *e, unsigned at, const u8 *p, size_t n)
{
    size_t i;
    for(i = 0; i < n; i++) x86emu_write_byte(e, at + i, p[i]);
}

static size_t tr_emit16(u8 *b, size_t n, u16 v)
{
    b[n++] = (u8)(v & 0xff);
    b[n++] = (u8)((v >> 8) & 0xff);
    return n;
}

/*
 * Assemble the recorder ISR at TR_HAND_BASE + slot*STRIDE and wire the
 * IVT entry for `vec` to it.  The ISR preserves every register it
 * touches (so a mid-REP restart keeps CX/SI/DI/AX), records the
 * interrupted remaining CX and return CS:IP from the stack frame,
 * snapshots 16 bytes at snap_addr into its record block and bumps the
 * per-vector hit counter, then IRETs.
 */
static int tr_install_recorder(x86emu_t *e, unsigned slot, u8 vec, unsigned snap_addr)
{
    u8 h[96];
    size_t n = 0;
    unsigned haddr = TR_HAND_BASE + slot * TR_HAND_STRIDE;
    unsigned rec = TR_REC_BASE + slot * TR_REC_STRIDE;

    #define TR_B(x)        do { h[n++] = (u8)(x); } while(0)
    #define TR_W16(v)      do { n = tr_emit16(h, n, (u16)(v)); } while(0)

    /* push ax, cx, si, di, bp */
    TR_B(0x50); TR_B(0x51); TR_B(0x56); TR_B(0x57); TR_B(0x55);
    TR_B(0x89); TR_B(0xe5);                         /* mov bp, sp */

    /* saved CX is at [bp+6] (five pushed words below the interrupt frame) */
    TR_B(0x8b); TR_B(0x46); TR_B(0x06);
    TR_B(0xa3); TR_W16(rec + REC_CX);

    /* return IP at [bp+10] */
    TR_B(0x8b); TR_B(0x46); TR_B(0x0a);
    TR_B(0xa3); TR_W16(rec + REC_RETIP);

    /* return CS at [bp+12] */
    TR_B(0x8b); TR_B(0x46); TR_B(0x0c);
    TR_B(0xa3); TR_W16(rec + REC_RETCS);

    /* saved flags at [bp+14] */
    TR_B(0x8b); TR_B(0x46); TR_B(0x0e);
    TR_B(0xa3); TR_W16(rec + REC_FLAGS);

    /* baked vector id */
    TR_B(0xb8); TR_B(vec); TR_B(0x00);
    TR_B(0xa3); TR_W16(rec + REC_VECTOR);

    /* inc word [rec + REC_HITS] */
    TR_B(0xff); TR_B(0x06); TR_W16(rec + REC_HITS);

    /*
     * Clear DF for the recorder's own snapshot copy: the interrupted
     * code may be running with DF=1 (backward REP).  IRET restores the
     * saved flags, so the resumed REP keeps its direction.
     */
    TR_B(0xfc);                                         /* cld */

    /* snapshot 16 bytes: mov si,snap; mov di,rec+SNAP; mov cx,16; rep movsb */
    TR_B(0xbe); TR_W16(snap_addr);
    TR_B(0xbf); TR_W16(rec + REC_SNAP);
    TR_B(0xb9); TR_B(0x10); TR_B(0x00);
    TR_B(0xf3); TR_B(0xa4);

    /* pop bp, di, si, cx, ax */
    TR_B(0x5d); TR_B(0x5f); TR_B(0x5e); TR_B(0x59); TR_B(0x58);
    TR_B(0xcf);                                 /* iret */

    #undef TR_B
    #undef TR_W16

    if(n > sizeof h) return -1;

    tr_load(e, haddr, h, n);
    x86emu_write_word(e, (unsigned)vec * 4, (u16)haddr);
    x86emu_write_word(e, (unsigned)vec * 4 + 2, 0);

    return 0;
}

static int replay_intr_cb(x86emu_t *e, u8 nr, unsigned type)
{
    struct irq_replay_result *r = (struct irq_replay_result *)e->_private;

    if(r && r->order_n < TR_ORDER_MAX) {
        r->order[r->order_n].vector = nr;
        r->order[r->order_n].type = type;
        r->order[r->order_n].count = x86emu_irq_count(e);
        r->order_n++;
    }
    return 0;   /* continue with the real IVT processing */
}

static void tr_read_rec(x86emu_t *e, unsigned slot, struct irq_rec *rec)
{
    unsigned rb = TR_REC_BASE + slot * TR_REC_STRIDE;
    unsigned k;

    memset(rec, 0, sizeof *rec);
    rec->installed = 1;
    rec->hits   = x86emu_read_word(e, rb + REC_HITS);
    rec->cx     = (u16)x86emu_read_word(e, rb + REC_CX);
    rec->ret_ip = (u16)x86emu_read_word(e, rb + REC_RETIP);
    rec->ret_cs = (u16)x86emu_read_word(e, rb + REC_RETCS);
    rec->flags  = (u16)x86emu_read_word(e, rb + REC_FLAGS);
    rec->vec    = (u8)x86emu_read_word(e, rb + REC_VECTOR);
    for(k = 0; k < 16; k++) rec->snap[k] = (u8)x86emu_read_byte(e, rb + REC_SNAP + k);
}

/*
 * The C in-memory replay routine: builds the firmware image, installs
 * real IVT recorder handlers, copies the event queue in, runs one or more
 * budget slices and collects every observation into `r`.  Returns 0 on
 * successful setup/execution (the stop reasons are in r->reasons[]).
 */
static int irq_replay(const struct irq_replay_spec *s, struct irq_replay_result *r)
{
    x86emu_t *e;
    size_t i, k;
    unsigned code_at, src_addr, dst_addr, snap_addr;

    memset(r, 0, sizeof *r);

    e = tr_fresh();
    if(!e) { r->setup_rc = -1; return -1; }

    if(s->cs) x86emu_set_seg_register(e, e->x86.R_CS_SEL, s->cs);
    if(s->ds) x86emu_set_seg_register(e, e->x86.R_DS_SEL, s->ds);
    if(s->es) x86emu_set_seg_register(e, e->x86.R_ES_SEL, s->es);
    if(s->ss) x86emu_set_seg_register(e, e->x86.R_SS_SEL, s->ss);

    e->x86.R_FLG = 2 | s->flags;
    code_at = s->code_at ? s->code_at : TR_CODE_AT;
    src_addr = s->src_addr ? s->src_addr : TR_SRC_ADDR;
    dst_addr = s->dst_addr ? s->dst_addr : TR_DST_ADDR;
    snap_addr = s->snap_addr ? s->snap_addr : dst_addr;

    e->x86.R_EIP = s->eip ? s->eip : code_at;
    e->x86.R_ESP = s->esp ? s->esp : TR_SP_INIT;
    e->x86.R_EAX = s->eax;
    e->x86.R_ECX = s->ecx;
    e->x86.R_EDX = s->edx;
    e->x86.R_EBX = s->ebx;
    e->x86.R_EBP = s->ebp;
    e->x86.R_ESI = s->esi;
    e->x86.R_EDI = s->edi;

    if(s->code && s->code_len) tr_load(e, code_at, s->code, s->code_len);
    if(s->src && s->src_len) tr_load(e, src_addr, s->src, s->src_len);
    for(i = 0; i < s->dst_len; i++)
        x86emu_write_byte(e, dst_addr + i, s->dst_fill);

    if(s->setup) s->setup(e, s->setup_arg);

    for(i = 0; i < s->nevents && i < TR_REC_MAX; i++) {
        if(tr_install_recorder(e, (unsigned)i, s->events[i].vector, snap_addr) != 0) {
            r->setup_rc = -2;
            x86emu_done(e);
            return -2;
        }
    }

    e->_private = r;
    x86emu_set_intr_handler(e, replay_intr_cb);

    if(x86emu_irq_enable(e) != X86EMU_IRQ_OK) {
        r->setup_rc = -3;
        x86emu_done(e);
        return -3;
    }
    if(s->nevents) {
        int rc = x86emu_irq_add_batch(e, s->events, s->nevents);
        if(rc != X86EMU_IRQ_OK) {
            r->setup_rc = rc;
            x86emu_done(e);
            return -4;
        }
    }

    if(s->nbudgets == 0) {
        r->reasons[0] = x86emu_run_irq(e, (u64)-1, &r->info[0]);
        r->nruns = 1;
    }
    else {
        for(i = 0; i < s->nbudgets && i < 8; i++) {
            r->reasons[i] = x86emu_run_irq(e, s->budgets[i], &r->info[i]);
            r->nruns++;
            if(s->after_run) s->after_run(e, i, s->after_arg);
        }
    }

    r->regs.eax = e->x86.R_EAX;
    r->regs.ecx = e->x86.R_ECX;
    r->regs.edx = e->x86.R_EDX;
    r->regs.ebx = e->x86.R_EBX;
    r->regs.esp = e->x86.R_ESP;
    r->regs.ebp = e->x86.R_EBP;
    r->regs.esi = e->x86.R_ESI;
    r->regs.edi = e->x86.R_EDI;
    r->regs.eip = e->x86.R_EIP;
    r->regs.eflg = e->x86.R_EFLG;
    r->regs.cs = e->x86.R_CS;
    r->regs.ss = e->x86.R_SS;
    r->regs.ds = e->x86.R_DS;
    r->regs.es = e->x86.R_ES;

    for(i = 0; i < 0x100; i++) r->intr_stats[i] = e->x86.intr_stats[i];

    r->count = x86emu_irq_count(e);
    r->pending = x86emu_irq_pending(e);
    r->delivered = r->info[r->nruns - 1].delivered;

    for(i = 0; i < s->nevents && i < TR_REC_MAX; i++)
        tr_read_rec(e, (unsigned)i, &r->rec[i]);
    for(i = 0; i < s->rec_slots && i < TR_REC_MAX; i++) {
        if(!r->rec[i].installed) tr_read_rec(e, (unsigned)i, &r->rec[i]);
    }

    r->mem_addr = s->mem_dump_addr ? s->mem_dump_addr : dst_addr;
    r->mem_len = s->mem_dump_len ? s->mem_dump_len : 8;
    if(r->mem_len > sizeof r->mem) r->mem_len = sizeof r->mem;
    for(k = 0; k < r->mem_len; k++)
        r->mem[k] = (u8)x86emu_read_byte(e, r->mem_addr + k);

    x86emu_done(e);
    return 0;
}

/*--------------------------- Setup callbacks ------------------------------*/

static void setup_popss_stack(x86emu_t *e, void *arg)
{
    (void)arg;
    x86emu_write_word(e, 0x8000, 0x0000);   /* POP SS loads SS=0 */
}

static void setup_chain_popss_stack(x86emu_t *e, void *arg)
{
    (void)arg;
    x86emu_write_word(e, 0x8000, 0x0000);  /* first POP SS */
    x86emu_write_word(e, 0x8002, 0x3333);  /* second POP SS would load 0x3333 */
}

static void setup_reverse_overlap(x86emu_t *e, void *arg)
{
    static const u8 pat[8] = {0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17};
    (void)arg;
    tr_load(e, 0x3000, pat, sizeof pat);
}

static void setup_repe_cmps(x86emu_t *e, void *arg)
{
    static const u8 dst[4] = {0x01,0x02,0x09,0x04};
    (void)arg;
    tr_load(e, 0x3000, dst, sizeof dst);
}

static void setup_cmps_equal(x86emu_t *e, void *arg)
{
    static const u8 dst[3] = {0x77,0x88,0x99};
    (void)arg;
    tr_load(e, 0x3000, dst, sizeof dst);
}

struct hlt_wait_state {
    x86emu_irq_event_t ev;
};

static void hlt_wait_after_run(x86emu_t *e, size_t run_idx, void *arg)
{
    struct hlt_wait_state *st = (struct hlt_wait_state *)arg;

    if(run_idx == 0) {
        /*
         * The environment unblocks interrupts (IF was clear, so the
         * first HLT parked) and posts the event.  The queue and logical
         * count must survive the slice boundary.
         */
        e->x86.R_FLG |= FB_IF;
        if(tr_install_recorder(e, 0, 0x40, TR_DST_ADDR) == 0)
            x86emu_irq_add(e, &st->ev);
    }
}

/*==========================================================================*/
/* GROUP queue                                                              */
/*==========================================================================*/

static int case_queue_order(void)
{
    /*
     * Add order deliberately shuffled; delivery must follow
     * (due, enqueue seq): due1/id4 -> vec40, due2/id2 -> vec41,
     * due2/id3 -> vec42, due5/id1 -> vec43.
     */
    static const u8 code[] = {
        0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,  /* 8 NOP */
        0xf4                                        /* HLT */
    };
    const x86emu_irq_event_t evs[4] = {
        { 5, 0x43, 1 },
        { 2, 0x41, 2 },
        { 2, 0x42, 3 },
        { 1, 0x40, 4 }
    };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 4;
    TASK_CHECK(irq_replay(&s, &r) == 0);

    TASK_CHECK(r.nruns == 1);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 4);
    TASK_CHECK(r.order[0].vector == 0x40);
    TASK_CHECK(r.order[1].vector == 0x41);
    TASK_CHECK(r.order[2].vector == 0x42);
    TASK_CHECK(r.order[3].vector == 0x43);
    TASK_CHECK(r.order[0].count == 1);
    TASK_CHECK(r.intr_stats[0x40] == 1);
    TASK_CHECK(r.intr_stats[0x41] == 1);
    TASK_CHECK(r.intr_stats[0x42] == 1);
    TASK_CHECK(r.intr_stats[0x43] == 1);
    TASK_CHECK(r.delivered == 4);
    TASK_CHECK(r.pending == 0);
    TASK_CHECK(r.rec[0].hits == 1);   /* slot0 = event index0 = vec 0x43 */
    TASK_CHECK(r.rec[1].hits == 1);   /* vec 0x41 */
    TASK_CHECK(r.rec[2].hits == 1);   /* vec 0x42 */
    TASK_CHECK(r.rec[3].hits == 1);   /* vec 0x40 */
    TASK_CHECK(r.rec[3].ret_cs == 0);
    TASK_CHECK(r.rec[3].ret_ip >= 0x1000 && r.rec[3].ret_ip <= 0x1009);
    return 0;
}

static int case_queue_same_due_two(void)
{
    /* Two events with identical due are delivered in enqueue order,
       both at the same mid-REP boundary (CX=2, two bytes copied). */
    static const u8 code[] = { 0xf3,0xa4, 0xf4 };  /* REP MOVSB; HLT */
    static const u8 src[4] = { 0x41,0x42,0x43,0x44 };
    const x86emu_irq_event_t evs[2] = {
        { 2, 0x40, 101 },
        { 2, 0x41, 102 }
    };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.src = src; s.src_len = sizeof src; s.src_addr = TR_SRC_ADDR;
    s.dst_addr = TR_DST_ADDR; s.dst_fill = 0x00; s.dst_len = 8;
    s.esi = TR_SRC_ADDR; s.edi = TR_DST_ADDR; s.ecx = 4;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 2;
    s.mem_dump_addr = TR_DST_ADDR; s.mem_dump_len = 4;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 2);
    TASK_CHECK(r.order[0].vector == 0x40);
    TASK_CHECK(r.order[1].vector == 0x41);
    TASK_CHECK(r.order[0].count == 2);
    TASK_CHECK(r.rec[0].hits == 1 && r.rec[1].hits == 1);
    TASK_CHECK(r.rec[0].cx == 2 && r.rec[1].cx == 2);
    TASK_CHECK(r.rec[0].ret_ip == 0x1000 && r.rec[1].ret_ip == 0x1000);
    TASK_CHECK(r.rec[0].snap[0] == 0x41 && r.rec[0].snap[1] == 0x42);
    TASK_CHECK(r.rec[1].snap[0] == 0x41 && r.rec[1].snap[1] == 0x42);
    TASK_CHECK(r.mem[0] == 0x41 && r.mem[1] == 0x42 &&
               r.mem[2] == 0x43 && r.mem[3] == 0x44);
    TASK_CHECK(r.regs.ecx == 0);
    TASK_CHECK(r.delivered == 2 && r.pending == 0);
    return 0;
}

static int case_queue_validation(void)
{
    x86emu_t *e = x86emu_new(X86EMU_PERM_RWX, 0);
    x86emu_irq_event_t ev = { 1, 0x40, 1 };
    x86emu_irq_event_t batch[3];
    x86emu_irq_info_t info;

    TASK_CHECK(e != NULL);
    TASK_CHECK(x86emu_irq_enable(NULL) == X86EMU_IRQ_E_PARAM);
    TASK_CHECK(x86emu_irq_add(NULL, &ev) == X86EMU_IRQ_E_PARAM);
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, NULL) == X86EMU_IRQ_E_PARAM);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_pending(e) == 1);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_E_DUP_ID);
    TASK_CHECK(x86emu_irq_pending(e) == 1);

    /* Batch containing an id already queued: atomic, nothing appended. */
    batch[0] = (x86emu_irq_event_t){ 2, 0x41, 2 };
    batch[1] = (x86emu_irq_event_t){ 3, 0x42, 3 };
    batch[2] = (x86emu_irq_event_t){ 1, 0x43, 1 };
    TASK_CHECK(x86emu_irq_add_batch(e, batch, 3) == X86EMU_IRQ_E_DUP_ID);
    TASK_CHECK(x86emu_irq_pending(e) == 1);

    /* Batch with an internal duplicate: also atomic. */
    batch[0] = (x86emu_irq_event_t){ 2, 0x41, 7 };
    batch[1] = (x86emu_irq_event_t){ 3, 0x42, 7 };
    TASK_CHECK(x86emu_irq_add_batch(e, batch, 2) == X86EMU_IRQ_E_DUP_ID);
    TASK_CHECK(x86emu_irq_pending(e) == 1);

    /* Valid batch and null array. */
    batch[0] = (x86emu_irq_event_t){ 2, 0x41, 10 };
    batch[1] = (x86emu_irq_event_t){ 3, 0x42, 11 };
    TASK_CHECK(x86emu_irq_add_batch(e, batch, 2) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_pending(e) == 3);
    TASK_CHECK(x86emu_irq_add_batch(e, NULL, 1) == X86EMU_IRQ_E_PARAM);
    TASK_CHECK(x86emu_irq_add_batch(e, batch, 0) == X86EMU_IRQ_OK);

    /* Protected mode is explicitly unsupported by the IRQ protocol. */
    e->x86.R_CR0 |= 1;
    TASK_CHECK(x86emu_irq_add(e, &(x86emu_irq_event_t){ 4, 0x44, 12 })
               == X86EMU_IRQ_E_MODE);
    TASK_CHECK(x86emu_run_irq(e, 100, &info) == X86EMU_IRQ_R_MODE);
    x86emu_done(e);

    /* Never-enabled emulator: queue API reports disabled. */
    e = x86emu_new(X86EMU_PERM_RWX, 0);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_E_DISABLED);
    TASK_CHECK(x86emu_run_irq(e, 100, NULL) == X86EMU_IRQ_R_MODE);
    TASK_CHECK(x86emu_irq_pending(e) == 0);
    x86emu_done(e);

    TASK_CHECK(x86emu_run_irq(NULL, 1, NULL) == X86EMU_IRQ_R_PARAM);
    return 0;
}

static int case_queue_copy_in(void)
{
    /*
     * The queue copies the event at enqueue time: mutate the caller's
     * struct afterwards; scheduling must still use the original due
     * (2) and vector (0x40), delivering mid-REP with CX=2.
     */
    static const u8 code[] = { 0xf3,0xa4, 0xf4 };
    static const u8 src[4] = { 0x71,0x72,0x73,0x74 };
    x86emu_t *e = tr_fresh();
    x86emu_irq_info_t inf;
    x86emu_irq_event_t ev = { 2, 0x40, 9 };

    TASK_CHECK(e != NULL);
    tr_load(e, 0x1000, code, sizeof code);
    tr_load(e, 0x2000, src, sizeof src);
    for(int i = 0; i < 4; i++) x86emu_write_byte(e, 0x3000 + i, 0);
    e->x86.R_FLG = 2 | FB_IF;
    e->x86.R_SI = 0x2000; e->x86.R_DI = 0x3000; e->x86.R_CX = 4;
    TASK_CHECK(tr_install_recorder(e, 0, 0x40, 0x3000) == 0);
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);

    /* Mutate the caller's copy after the library has copied it in. */
    ev.due = 99;
    ev.vector = 0x41;
    ev.id = 999;

    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_HALT);
    TASK_CHECK(e->x86.intr_stats[0x40] == 1);
    TASK_CHECK(e->x86.intr_stats[0x41] == 0);
    TASK_CHECK(x86emu_read_word(e, 0x5000) == 2);   /* CX at delivery */
    TASK_CHECK(x86emu_read_word(e, 0x5002) == 0x1000);
    TASK_CHECK(x86emu_read_byte(e, 0x3000) == 0x71);
    TASK_CHECK(x86emu_read_byte(e, 0x3003) == 0x74);
    TASK_CHECK(x86emu_irq_pending(e) == 0);
    x86emu_done(e);
    return 0;
}

/*==========================================================================*/
/* GROUP windows                                                            */
/*==========================================================================*/

static int case_window_sti_one(void)
{
    /* STI (IF 0->1) opens a window consumed by the next instruction
       (NOP); delivery happens at the NOP boundary, returning to HLT. */
    static const u8 code[] = { 0xfb, 0x90, 0xf4 };  /* STI; NOP; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = 0;                          /* IF starts clear */
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1 && r.order[0].vector == 0x40);
    TASK_CHECK(r.order[0].count == 2);   /* STI=1, NOP=2 at delivery */
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1002); /* HLT address, i.e. before it */
    TASK_CHECK(r.rec[0].ret_cs == 0);
    return 0;
}

static int case_window_sti_sti(void)
{
    /* IF already 1 at the second STI: no new window.  The window opened
       by the first STI is consumed by the second STI itself, so the
       IRQ is delivered before the third instruction (HLT at 0x1002). */
    static const u8 code[] = { 0xfb, 0xfb, 0xf4 };  /* STI; STI; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = 0;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.order[0].count == 2);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1002); /* return to HLT, not past it */
    return 0;
}

static int case_window_if0_suspends(void)
{
    /* IF=0: due event stays queued through NOPs and the first HLT
       (wait reason).  The test then enables IF between run slices;
       the resumed run delivers the intact event at the HLT+1 slot. */
    static const u8 code[] = { 0x90,0x90, 0xf4, 0xf4 }; /* NOP;NOP;HLT;HLT */
    const u64 budgets[2] = { (u64)-1, (u64)-1 };
    struct hlt_wait_state st;
    struct irq_replay_spec s;
    struct irq_replay_result r;

    st.ev = (x86emu_irq_event_t){ 1, 0x40, 1 };

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = 0;                          /* IF clear */
    s.budgets = budgets; s.nbudgets = 2;
    s.after_run = hlt_wait_after_run;
    s.after_arg = &st;
    s.rec_slots = 1;
    /* The event is added by the after-run callback on slice 0; the
       spec queue starts empty.  hlt_wait_after_run installs the
       recorder and enqueues st.ev.  For slice 0 there is no event. */

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.nruns == 2);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.reasons[1] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.order[0].vector == 0x40);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1003); /* second HLT location */
    TASK_CHECK(r.delivered == 1 && r.pending == 0);
    return 0;
}

static int case_window_mov_ss(void)
{
    /* Isolated MOV SS,AX opens a window; the following NOP consumes
       it and the IRQ returns to the HLT at 0x1003. */
    static const u8 code[] = { 0x8e,0xd0, 0x90, 0xf4 }; /* MOV SS,AX; NOP; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.eax = 0;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1003);
    TASK_CHECK(r.regs.ss == 0);
    return 0;
}

static int case_window_pop_ss(void)
{
    /* Isolated POP SS (value 0 pre-pushed) opens a window consumed by
       the following NOP; IRQ returns to HLT at 0x1002 and SP has
       advanced by the POP. */
    static const u8 code[] = { 0x17, 0x90, 0xf4 };       /* POP SS; NOP; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.setup = setup_popss_stack;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1002);
    TASK_CHECK(r.regs.ss == 0);
    TASK_CHECK((u16)r.regs.esp == 0x8002);
    return 0;
}

static int case_window_chain_movss(void)
{
    /* Two consecutive MOV SS: the second (MOV SS,BX=0x2222) meets the
       still-open window and must be rejected before its side effects. */
    static const u8 code[] = {
        0x8e,0xd0,                 /* MOV SS, AX (AX=0) */
        0x8e,0xd3,                 /* MOV SS, BX (BX=0x2222) */
        0xf4                       /* HLT */
    };
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.eax = 0; s.ebx = 0x2222;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_CHAIN);
    TASK_CHECK(r.info[0].reason == X86EMU_IRQ_R_CHAIN);
    TASK_CHECK(r.order_n == 0);
    TASK_CHECK(r.delivered == 0);
    TASK_CHECK(r.pending == 1);
    TASK_CHECK(r.regs.ss == 0x0000);   /* second load never applied */
    TASK_CHECK(r.info[0].count == 1);   /* only the first MOV SS committed */
    return 0;
}

static int case_window_chain_popss(void)
{
    /* Two consecutive POP SS: the second is rejected before its stack
       read/SP update; SP stays at 0x8002 after the first POP. */
    static const u8 code[] = { 0x17, 0x17, 0xf4 };  /* POP SS; POP SS; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.setup = setup_chain_popss_stack;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_CHAIN);
    TASK_CHECK(r.order_n == 0);
    TASK_CHECK(r.delivered == 0);
    TASK_CHECK(r.regs.ss == 0);
    TASK_CHECK((u16)r.regs.esp == 0x8002);
    TASK_CHECK(r.info[0].count == 1);
    return 0;
}

static int case_window_sti_then_movss(void)
{
    /* A window opened by STI is still valid when MOV SS arrives: the
       chained SS load is rejected with unsupported_chain semantics. */
    static const u8 code[] = { 0xfb, 0x8e,0xd0, 0xf4 }; /* STI; MOV SS,AX; HLT */
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = 0;
    s.eax = 0;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_CHAIN);
    TASK_CHECK(r.order_n == 0);
    TASK_CHECK(r.regs.ss == 0);
    TASK_CHECK(r.info[0].count == 1);   /* STI committed */
    return 0;
}

/*==========================================================================*/
/* GROUP rep                                                                */
/*==========================================================================*/

static int case_rep_minimal_partial(void)
{
    /* The headline example: IF=1, no suppression window, CX=4
       REP MOVSB, event due=2.  The handler sees two bytes copied and
       CX=2; IRET resumes the REP and exactly four copies happen. */
    static const u8 code[] = { 0xf3,0xa4, 0xf4 };
    static const u8 src[4] = { 0x41,0x42,0x43,0x44 };
    const x86emu_irq_event_t evs[1] = { { 2, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.src = src; s.src_len = sizeof src;
    s.dst_addr = TR_DST_ADDR; s.dst_fill = 0x00; s.dst_len = 8;
    s.esi = TR_SRC_ADDR; s.edi = TR_DST_ADDR; s.ecx = 4;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 1;
    s.mem_dump_addr = TR_DST_ADDR; s.mem_dump_len = 4;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.order[0].vector == 0x40);
    TASK_CHECK(r.order[0].count == 2);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].cx == 2);
    TASK_CHECK(r.rec[0].ret_ip == 0x1000);
    TASK_CHECK(r.rec[0].ret_cs == 0);
    TASK_CHECK(r.rec[0].snap[0] == 0x41);
    TASK_CHECK(r.rec[0].snap[1] == 0x42);
    TASK_CHECK(r.rec[0].snap[2] == 0x00);
    TASK_CHECK(r.mem[0] == 0x41 && r.mem[1] == 0x42 &&
               r.mem[2] == 0x43 && r.mem[3] == 0x44);
    TASK_CHECK(r.regs.ecx == 0);
    TASK_CHECK((u16)r.regs.esi == 0x2004);
    TASK_CHECK((u16)r.regs.edi == 0x3004);
    return 0;
}

static int case_rep_sti_split_compare(void)
{
    /*
     * Explicit control: IF=0; STI; REP MOVSB CX=4; event due=1.
     * STI opens a window; delivery is deferred to the first REP
     * element boundary (logical count 2), where CX=3 and only the
     * first byte is written.  Compare one generous run against the
     * split budget sequence 1 + 1 + rest: both must deliver at the
     * same boundary with identical records and final memory.
     */
    static const u8 code[] = { 0xfb, 0xf3,0xa4, 0xf4 }; /* STI; REP MOVSB; HLT */
    static const u8 src[4] = { 0x41,0x42,0x43,0x44 };
    const x86emu_irq_event_t evs[1] = { { 1, 0x40, 1 } };
    const u64 split_budgets[3] = { 1, 1, (u64)-1 };
    struct irq_replay_spec sf, ss;
    struct irq_replay_result rf, rs;
    size_t k;

    memset(&sf, 0, sizeof sf);
    sf.code = code; sf.code_len = sizeof code;
    sf.src = src; sf.src_len = sizeof src;
    sf.dst_addr = TR_DST_ADDR; sf.dst_fill = 0x00; sf.dst_len = 8;
    sf.esi = TR_SRC_ADDR; sf.edi = TR_DST_ADDR; sf.ecx = 4;
    sf.flags = 0;                          /* IF=0 before STI */
    sf.events = evs; sf.nevents = 1;
    sf.mem_dump_addr = TR_DST_ADDR; sf.mem_dump_len = 4;

    ss = sf;
    ss.budgets = split_budgets; ss.nbudgets = 3;

    TASK_CHECK(irq_replay(&sf, &rf) == 0);
    TASK_CHECK(irq_replay(&ss, &rs) == 0);

    /* Full run: single HALT finish. */
    TASK_CHECK(rf.nruns == 1);
    TASK_CHECK(rf.reasons[0] == X86EMU_IRQ_R_HALT);

    /* Split run: budget after STI (count 1), budget after first
       element (count 2, window cleared, delivery suppressed by
       budget priority), then the rest delivers and finishes. */
    TASK_CHECK(rs.nruns == 3);
    TASK_CHECK(rs.reasons[0] == X86EMU_IRQ_R_BUDGET);
    TASK_CHECK(rs.reasons[1] == X86EMU_IRQ_R_BUDGET);
    TASK_CHECK(rs.reasons[2] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(rs.info[0].count == 1 && rs.info[0].units == 1);
    TASK_CHECK(rs.info[1].count == 2 && rs.info[1].units == 1);
    TASK_CHECK(rs.info[1].pending == 1);
    TASK_CHECK(rs.info[2].delivered == 1);

    /* Both modes deliver exactly once, at logical count 2. */
    TASK_CHECK(rf.order_n == 1 && rs.order_n == 1);
    TASK_CHECK(rf.order[0].vector == 0x40 && rs.order[0].vector == 0x40);
    TASK_CHECK(rf.order[0].count == 2 && rs.order[0].count == 2);

    /* The handler observation is identical: CX=3, REP start 0x1001,
       only the first destination byte written. */
    TASK_CHECK(rf.rec[0].hits == 1 && rs.rec[0].hits == 1);
    TASK_CHECK(rf.rec[0].cx == 3 && rs.rec[0].cx == 3);
    TASK_CHECK(rf.rec[0].ret_ip == 0x1001 && rs.rec[0].ret_ip == 0x1001);
    TASK_CHECK(rf.rec[0].ret_cs == 0 && rs.rec[0].ret_cs == 0);
    TASK_CHECK(rf.rec[0].snap[0] == 0x41 && rs.rec[0].snap[0] == 0x41);
    TASK_CHECK(rf.rec[0].snap[1] == 0x00 && rs.rec[0].snap[1] == 0x00);

    for(k = 0; k < 16; k++)
        TASK_CHECK(rf.rec[0].snap[k] == rs.rec[0].snap[k]);
    for(k = 0; k < 4; k++)
        TASK_CHECK(rf.mem[k] == rs.mem[k]);

    TASK_CHECK(rf.mem[0] == 0x41 && rf.mem[1] == 0x42 &&
               rf.mem[2] == 0x43 && rf.mem[3] == 0x44);
    TASK_CHECK(rs.mem[0] == 0x41 && rs.mem[1] == 0x42 &&
               rs.mem[2] == 0x43 && rs.mem[3] == 0x44);
    TASK_CHECK(rf.regs.ecx == 0 && rs.regs.ecx == 0);
    return 0;
}

static int case_rep_reverse_overlap(void)
{
    /*
     * STD + REP MOVSB copying 6 bytes backwards from 0x3005 to
     * 0x3007 (destination overlaps source by 2).  STD is commit unit
     * 1, so due=3 lands after the second REP element: CX=4 and the
     * two high bytes are already moved.  The completed backward copy
     * yields {10..15} at 0x3002..3007.
     */
    static const u8 code[] = { 0xfd, 0xf3,0xa4, 0xf4 }; /* STD; REP MOVSB; HLT */
    const x86emu_irq_event_t evs[1] = { { 3, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.setup = setup_reverse_overlap;
    s.src_addr = 0x3000; s.src = NULL; s.src_len = 0;
    s.dst_addr = 0x3002; s.dst_len = 0;
    s.snap_addr = 0x3002;
    s.esi = 0x3005; s.edi = 0x3007; s.ecx = 6;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 1;
    s.mem_dump_addr = 0x3002; s.mem_dump_len = 6;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order[0].count == 3);
    TASK_CHECK(r.rec[0].cx == 4);
    TASK_CHECK(r.rec[0].ret_ip == 0x1001);   /* REP (with no extra prefix) */
    /* At the interrupt: 0x3002..3005 still original 12..15,
       0x3006=0x14 (elem2), 0x3007=0x15 (elem1). */
    TASK_CHECK(r.rec[0].snap[0] == 0x12);
    TASK_CHECK(r.rec[0].snap[1] == 0x13);
    TASK_CHECK(r.rec[0].snap[2] == 0x14);
    TASK_CHECK(r.rec[0].snap[3] == 0x15);
    TASK_CHECK(r.rec[0].snap[4] == 0x14);
    TASK_CHECK(r.rec[0].snap[5] == 0x15);
    /* Final backward memmove semantics. */
    TASK_CHECK(r.mem[0] == 0x10 && r.mem[1] == 0x11 &&
               r.mem[2] == 0x12 && r.mem[3] == 0x13 &&
               r.mem[4] == 0x14 && r.mem[5] == 0x15);
    TASK_CHECK((u16)r.regs.esi == 0x2fff);
    TASK_CHECK((u16)r.regs.edi == 0x3001);
    TASK_CHECK(r.regs.ecx == 0);
    return 0;
}

static int case_rep_all_five_kinds(void)
{
    /* Every REP string op counts one unit per element and can be
       interrupted at the second element with the REP start as the
       return address and CX=1 remaining. */
    struct kind {
        const char *name;
        u8 code[4]; size_t code_len;
        u32 eax, ecx, esi, edi, flags;
        unsigned src_addr, dst_addr, snap;
        const u8 *src; size_t src_len;
        u8 dst_fill, dst_len;
        u8 vec;
        u16 expect_cx;
        u8 check_byte;
        void (*setup)(x86emu_t *, void *);
    } kinds[5];
    static const u8 src_mov[3] = { 0xaa,0xbb,0xcc };
    static const u8 src_lod[3] = { 0x11,0x22,0x33 };
    static const u8 src_cmp[3] = { 0x77,0x88,0x99 };
    static const u8 dst_scas[3] = { 0x41,0x41,0x99 };
        x86emu_irq_event_t ev;
        int k;

    memset(kinds, 0, sizeof kinds);

    /* MOVSB */
    kinds[0].name = "movsb";
    kinds[0].code[0]=0xf3; kinds[0].code[1]=0xa4; kinds[0].code[2]=0xf4;
    kinds[0].code_len=3;
    kinds[0].ecx=3; kinds[0].esi=0x2000; kinds[0].edi=0x3000; kinds[0].flags=FB_IF;
    kinds[0].src_addr=0x2000; kinds[0].src=src_mov; kinds[0].src_len=3;
    kinds[0].dst_addr=0x3000; kinds[0].dst_fill=0; kinds[0].dst_len=3;
    kinds[0].snap=0x3000; kinds[0].vec=0x40; kinds[0].expect_cx=1;
    kinds[0].check_byte=0xaa;

    /* STOSB */
    kinds[1].name = "stosb";
    kinds[1].code[0]=0xf3; kinds[1].code[1]=0xaa; kinds[1].code[2]=0xf4;
    kinds[1].code_len=3;
    kinds[1].eax=0x5a; kinds[1].ecx=3; kinds[1].edi=0x3000; kinds[1].flags=FB_IF;
    kinds[1].dst_addr=0x3000; kinds[1].dst_fill=0x00; kinds[1].dst_len=3;
    kinds[1].snap=0x3000; kinds[1].vec=0x41; kinds[1].expect_cx=1;
    kinds[1].check_byte=0x5a;

    /* LODSB */
    kinds[2].name = "lodsb";
    kinds[2].code[0]=0xf3; kinds[2].code[1]=0xac; kinds[2].code[2]=0xf4;
    kinds[2].code_len=3;
    kinds[2].ecx=3; kinds[2].esi=0x2000; kinds[2].flags=FB_IF;
    kinds[2].src_addr=0x2000; kinds[2].src=src_lod; kinds[2].src_len=3;
    kinds[2].vec=0x42; kinds[2].expect_cx=1;
    kinds[2].check_byte=0x33;   /* final AL = last loaded byte */

    /* CMPSB (identical operands, REPE keeps going through all 3) */
    kinds[3].name = "cmpsb";
    kinds[3].code[0]=0xf3; kinds[3].code[1]=0xa6; kinds[3].code[2]=0xf4;
    kinds[3].code_len=3;
    kinds[3].ecx=3; kinds[3].esi=0x2000; kinds[3].edi=0x3000; kinds[3].flags=FB_IF;
    kinds[3].src_addr=0x2000; kinds[3].src=src_cmp; kinds[3].src_len=3;
    kinds[3].dst_addr=0x3000;
    kinds[3].snap = 0x3000; kinds[3].vec=0x43; kinds[3].expect_cx=1;
    kinds[3].check_byte = 0x77;
    kinds[3].setup = setup_cmps_equal;

    /* SCASB (AL=0x41; first two match, third differs) */
    kinds[4].name = "scasb";
    kinds[4].code[0]=0xf3; kinds[4].code[1]=0xae; kinds[4].code[2]=0xf4;
    kinds[4].code_len=3;
    kinds[4].eax=0x41; kinds[4].ecx=3; kinds[4].edi=0x3000; kinds[4].flags=FB_IF;
    kinds[4].src_addr=0x3000; kinds[4].src=dst_scas; kinds[4].src_len=3;
    kinds[4].snap=0x3000; kinds[4].vec=0x44; kinds[4].expect_cx=1;
    kinds[4].check_byte=0x41;

    ev.due = 2; ev.id = 500;

    for(k = 0; k < 5; k++) {
        struct irq_replay_spec s;
        struct irq_replay_result r;

        memset(&s, 0, sizeof s);
        s.code = kinds[k].code; s.code_len = kinds[k].code_len;
        s.eax = kinds[k].eax; s.ecx = kinds[k].ecx;
        s.esi = kinds[k].esi; s.edi = kinds[k].edi;
        s.flags = kinds[k].flags;
        s.src_addr = kinds[k].src_addr; s.src = kinds[k].src; s.src_len = kinds[k].src_len;
        s.dst_addr = kinds[k].dst_addr; s.dst_fill = kinds[k].dst_fill; s.dst_len = kinds[k].dst_len;
        s.snap_addr = kinds[k].snap;
        s.setup = kinds[k].setup;
        ev.vector = kinds[k].vec;
        s.events = &ev; s.nevents = 1;
        s.mem_dump_addr = kinds[k].dst_addr ? kinds[k].dst_addr : kinds[k].snap;
        s.mem_dump_len = 3;

        TASK_CHECK(irq_replay(&s, &r) == 0);
        TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
        TASK_CHECK(r.order_n == 1);
        TASK_CHECK(r.rec[0].hits == 1);
        TASK_CHECK(r.rec[0].cx == kinds[k].expect_cx);
        TASK_CHECK(r.rec[0].ret_ip == 0x1000);
        TASK_CHECK(r.regs.ecx == 0);

        if(k == 0) {
            TASK_CHECK(r.mem[0] == 0xaa && r.mem[1] == 0xbb);
        }
        if(k == 1) {
            TASK_CHECK(r.rec[0].snap[0] == 0x5a && r.rec[0].snap[1] == 0x5a);
            TASK_CHECK(r.mem[0] == 0x5a && r.mem[2] == 0x5a);
        }
        if(k == 2) {
            TASK_CHECK((u8)r.regs.eax == 0x33);
            TASK_CHECK((u16)r.regs.esi == 0x2003);
        }
        if(k == 3) {
            TASK_CHECK(r.rec[0].cx == 1);
        }
        if(k == 4) {
            TASK_CHECK(r.rec[0].cx == 1);
            /* Third SCAS compared 0x41 with 0x99 and terminated REPE:
               ZF must be clear after the resumed remainder. */
            TASK_CHECK((r.regs.eflg & FB_ZF) == 0);
        }
        (void)kinds[k].check_byte;
    }
    return 0;
}

static int case_rep_sizes_override(void)
{
    /* (a) 0x67 address-size prefix: ECX/ESI/EDI, restart at the
       full instruction start 0x1000 (including the prefix). */
    {
        static const u8 code[] = { 0x67, 0xf3,0xa4, 0xf4 }; /* a32 REP MOVSB; HLT */
        static const u8 src[4] = { 0x61,0x62,0x63,0x64 };
        const x86emu_irq_event_t evs[1] = { { 2, 0x40, 1 } };
        struct irq_replay_spec s; struct irq_replay_result r;

        memset(&s, 0, sizeof s);
        s.code = code; s.code_len = sizeof code;
        s.src = src; s.src_len = 4;
        s.dst_addr = TR_DST_ADDR; s.dst_fill = 0; s.dst_len = 4;
        s.esi = 0x2000; s.edi = 0x3000; s.ecx = 4;
        s.flags = FB_IF;
        s.events = evs; s.nevents = 1;
        s.mem_dump_addr = TR_DST_ADDR; s.mem_dump_len = 4;
        TASK_CHECK(irq_replay(&s, &r) == 0);
        TASK_CHECK(r.rec[0].cx == 2);
        TASK_CHECK(r.rec[0].ret_ip == 0x1000);
        TASK_CHECK(r.mem[0] == 0x61 && r.mem[3] == 0x64);
        TASK_CHECK(r.regs.ecx == 0);
    }

    /* (b) 0x66 operand-size + REP MOVSD: one element is 4 bytes;
       due=1 interrupts after the first dword, ECX=1. */
    {
        static const u8 code[] = { 0x66, 0xf3,0xa5, 0xf4 }; /* o32 REP MOVSD; HLT */
        static const u8 src[8] = { 0xef,0xbe,0xad,0xde, 0xbe,0xba,0xfe,0xca };
        const x86emu_irq_event_t evs[1] = { { 1, 0x40, 2 } };
        struct irq_replay_spec s; struct irq_replay_result r;

        memset(&s, 0, sizeof s);
        s.code = code; s.code_len = sizeof code;
        s.src = src; s.src_len = 8;
        s.dst_addr = TR_DST_ADDR; s.dst_fill = 0; s.dst_len = 8;
        s.esi = 0x2000; s.edi = 0x3000; s.ecx = 2;
        s.flags = FB_IF;
        s.events = evs; s.nevents = 1;
        s.mem_dump_addr = TR_DST_ADDR; s.mem_dump_len = 8;
        TASK_CHECK(irq_replay(&s, &r) == 0);
        TASK_CHECK(r.rec[0].cx == 1);
        TASK_CHECK(r.rec[0].ret_ip == 0x1000);
        TASK_CHECK(r.rec[0].snap[0] == 0xef && r.rec[0].snap[3] == 0xde);
        TASK_CHECK(r.mem[0] == 0xef && r.mem[3] == 0xde);
        TASK_CHECK(r.mem[4] == 0xbe && r.mem[7] == 0xca);
        TASK_CHECK(r.regs.ecx == 0);
    }

    /* (c) CS segment override on the MOVSB source: 2E F3 A4 reads
       from CS:SI (CS base 0 == linear 0x2000). */
    {
        static const u8 code[] = { 0x2e, 0xf3,0xa4, 0xf4 }; /* CS: REP MOVSB; HLT */
        static const u8 src[4] = { 0x55,0x66,0x77,0x88 };
        const x86emu_irq_event_t evs[1] = { { 2, 0x40, 3 } };
        struct irq_replay_spec s; struct irq_replay_result r;

        memset(&s, 0, sizeof s);
        s.code = code; s.code_len = sizeof code;
        s.src = src; s.src_len = 4;
        s.src_addr = 0x2000;
        s.dst_addr = TR_DST_ADDR; s.dst_fill = 0; s.dst_len = 4;
        s.esi = 0x2000; s.edi = 0x3000; s.ecx = 4;
        s.flags = FB_IF;
        s.events = evs; s.nevents = 1;
        s.mem_dump_addr = TR_DST_ADDR; s.mem_dump_len = 4;
        TASK_CHECK(irq_replay(&s, &r) == 0);
        TASK_CHECK(r.rec[0].ret_ip == 0x1000);
        TASK_CHECK(r.mem[0] == 0x55 && r.mem[1] == 0x66 &&
                   r.mem[2] == 0x77 && r.mem[3] == 0x88);
    }
    return 0;
}

static int case_rep_repe_condition(void)
{
    /*
     * REPE CMPSB CX=4 against buffers mismatching at element 3.
     * due=3 lands exactly on the condition-terminated boundary:
     * the REP has ended, so the pushed return address is the
     * following instruction (MOV AL,0x77 at 0x1002), CX=1 remains.
     */
    static const u8 code[] = {
        0xf3,0xa6,                 /* REPE CMPSB */
        0xb0,0x77,                 /* MOV AL, 0x77 */
        0xf4                       /* HLT */
    };
    static const u8 src[4] = { 0x01,0x02,0x03,0x04 };
    const x86emu_irq_event_t evs[1] = { { 3, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.src = src; s.src_len = sizeof src; s.src_addr = 0x2000;
    s.setup = setup_repe_cmps;     /* dst 0x3000 = 01 02 09 04 */
    s.dst_addr = 0x3000; s.dst_len = 0;
    s.esi = 0x2000; s.edi = 0x3000; s.ecx = 4;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.order[0].count == 3);
    TASK_CHECK(r.rec[0].cx == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1002);   /* MOV AL,0x77, not REP start */
    TASK_CHECK((u8)r.regs.eax == 0x77);
    TASK_CHECK(r.regs.ecx == 1);
    return 0;
}

/*==========================================================================*/
/* GROUP lifecycle                                                          */
/*==========================================================================*/

static int case_life_clone_independent(void)
{
    /*
     * Run the STI+REP control for one budget slice (stops after STI,
     * count=1), clone the emulator, then evolve the two copies with
     * disjoint queues and run them to completion.  The IRQ state and
     * queue must be independent deep copies.
     */
    static const u8 code[] = { 0xfb, 0xf3,0xa4, 0xf4 };
    static const u8 src[4] = { 0x41,0x42,0x43,0x44 };
    x86emu_t *e, *c;
    x86emu_irq_info_t inf;
    x86emu_irq_event_t ev0 = { 1, 0x40, 1 };
    x86emu_irq_event_t ev_e = { 1, 0x42, 3 };
    x86emu_irq_event_t ev_c1 = { 1, 0x41, 2 };
    x86emu_irq_event_t ev_c2 = { 9, 0x43, 4 };

    e = tr_fresh();
    TASK_CHECK(e != NULL);
    tr_load(e, 0x1000, code, sizeof code);
    tr_load(e, 0x2000, src, sizeof src);
    for(size_t i = 0; i < 8; i++) x86emu_write_byte(e, 0x3000 + i, 0x00);
    e->x86.R_FLG = 2;                 /* IF=0; STI enables */
    e->x86.R_SI = 0x2000; e->x86.R_DI = 0x3000; e->x86.R_CX = 4;
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev0) == X86EMU_IRQ_OK);

    TASK_CHECK(x86emu_run_irq(e, 1, &inf) == X86EMU_IRQ_R_BUDGET);
    TASK_CHECK(inf.count == 1 && inf.pending == 1);

    c = x86emu_clone(e);
    TASK_CHECK(c != NULL);
    TASK_CHECK(c->irq != NULL && e->irq != c->irq);
    TASK_CHECK(x86emu_irq_pending(c) == 1);
    TASK_CHECK(x86emu_irq_count(c) == 1);

    /* Diverge the queues. */
    TASK_CHECK(x86emu_irq_add(e, &ev_e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(c, &ev_c1) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(c, &ev_c2) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_pending(e) == 2);
    TASK_CHECK(x86emu_irq_pending(c) == 3);

    /* Real IVT recorders in each clone (memory was cloned too). */
    TASK_CHECK(tr_install_recorder(e, 0, 0x40, 0x3000) == 0);
    TASK_CHECK(tr_install_recorder(e, 1, 0x42, 0x3000) == 0);
    TASK_CHECK(tr_install_recorder(c, 0, 0x40, 0x3000) == 0);
    TASK_CHECK(tr_install_recorder(c, 1, 0x41, 0x3000) == 0);
    TASK_CHECK(tr_install_recorder(c, 2, 0x43, 0x3000) == 0);

    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_HALT);
    TASK_CHECK(e->x86.intr_stats[0x40] == 1);
    TASK_CHECK(e->x86.intr_stats[0x42] == 1);
    TASK_CHECK(e->x86.intr_stats[0x41] == 0);
    TASK_CHECK(x86emu_irq_pending(e) == 0);

    TASK_CHECK(x86emu_run_irq(c, (u64)-1, &inf) == X86EMU_IRQ_R_HALT);
    TASK_CHECK(c->x86.intr_stats[0x40] == 1);
    TASK_CHECK(c->x86.intr_stats[0x41] == 1);
    TASK_CHECK(c->x86.intr_stats[0x43] == 1);
    TASK_CHECK(c->x86.intr_stats[0x42] == 0);
    TASK_CHECK(x86emu_irq_pending(c) == 0);

    /* The copies' memory evolved independently through the REP. */
    TASK_CHECK(x86emu_read_byte(e, 0x3003) == 0x44);
    TASK_CHECK(x86emu_read_byte(c, 0x3003) == 0x44);

    x86emu_done(e);
    x86emu_done(c);
    return 0;
}

static int case_life_reset_clears(void)
{
    static const u8 code[] = { 0xf3,0xa4, 0xf4 };
    static const u8 src[4] = { 0x81,0x82,0x83,0x84 };
    static const u8 warm[] = { 0x90, 0xf4 };   /* NOP; HLT for the pre-reset slice */
    x86emu_t *e = tr_fresh();
    x86emu_irq_info_t inf;
    const x86emu_irq_event_t ev = { 2, 0x40, 1 };

    TASK_CHECK(e != NULL);

    /* Create real scheduler state with one budget slice before reset. */
    tr_load(e, 0x1000, warm, sizeof warm);
    e->x86.R_FLG = 2 | FB_IF;
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_run_irq(e, 1, &inf) == X86EMU_IRQ_R_BUDGET);
    TASK_CHECK(inf.count == 1);

    x86emu_reset(e);
    TASK_CHECK(e->irq == NULL);
    TASK_CHECK(x86emu_irq_pending(e) == 0);
    TASK_CHECK(x86emu_irq_count(e) == 0);

    /* After reset the emulator is fully usable with IRQ re-enabled. */
    x86emu_set_seg_register(e, e->x86.R_CS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_DS_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_ES_SEL, 0);
    x86emu_set_seg_register(e, e->x86.R_SS_SEL, 0);
    e->x86.R_EIP = 0x1000; e->x86.R_SP = 0x8000;
    e->x86.R_FLG = 2 | FB_IF;
    tr_load(e, 0x1000, code, sizeof code);
    tr_load(e, 0x2000, src, sizeof src);
    for(int i = 0; i < 4; i++) x86emu_write_byte(e, 0x3000 + i, 0);
    e->x86.R_SI = 0x2000; e->x86.R_DI = 0x3000; e->x86.R_CX = 4;
    TASK_CHECK(tr_install_recorder(e, 0, 0x40, 0x3000) == 0);
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_HALT);
    TASK_CHECK(x86emu_read_byte(e, 0x3000) == 0x81);
    TASK_CHECK(x86emu_read_byte(e, 0x3003) == 0x84);
    TASK_CHECK(x86emu_read_word(e, 0x5000) == 2);
    x86emu_done(e);
    return 0;
}

static int case_life_hlt_wake(void)
{
    /*
     * HLT with IF=1 and a future event (due=5): the logical clock is
     * advanced to 5, the IRQ is delivered and execution resumes at
     * HLT+1 (MOV AL,0x5A) before the final HLT.
     */
    static const u8 code[] = { 0xf4, 0xb0,0x5a, 0xf4 }; /* HLT; MOV AL,5A; HLT */
    const x86emu_irq_event_t evs[1] = { { 5, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = FB_IF;
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 1);
    TASK_CHECK(r.order[0].count == 5);
    TASK_CHECK(r.rec[0].hits == 1);
    TASK_CHECK(r.rec[0].ret_ip == 0x1001);   /* after first HLT */
    TASK_CHECK((u8)r.regs.eax == 0x5a);
    return 0;
}

static int case_life_hlt_wait_if0(void)
{
    /* HLT with IF=0 and a pending future event: park with HALT reason,
       no delivery, and the continuation never runs. */
    static const u8 code[] = { 0xf4, 0xb0,0x5a, 0xf4 };
    const x86emu_irq_event_t evs[1] = { { 5, 0x40, 1 } };
    struct irq_replay_spec s;
    struct irq_replay_result r;

    memset(&s, 0, sizeof s);
    s.code = code; s.code_len = sizeof code;
    s.flags = 0;                          /* IF clear */
    s.events = evs; s.nevents = 1;

    TASK_CHECK(irq_replay(&s, &r) == 0);
    TASK_CHECK(r.reasons[0] == X86EMU_IRQ_R_HALT);
    TASK_CHECK(r.order_n == 0);
    TASK_CHECK(r.delivered == 0);
    TASK_CHECK(r.pending == 1);
    TASK_CHECK((u8)r.regs.eax == 0x00);   /* MOV AL,0x5A never executed */
    return 0;
}

static int g_stop_fire;
static int life_stop_code_cb(x86emu_t *e)
{
    if(g_stop_fire) {
        g_stop_fire = 0;
        x86emu_stop(e);                   /* explicit caller stop */
    }
    return 0;
}

static int case_life_explicit_stop(void)
{
    /* An explicit x86emu_stop() always wins and is never auto-woken by
       queued events; a later run_irq returns STOP immediately. */
    static const u8 code[] = { 0x90, 0xf4 };
    x86emu_t *e = tr_fresh();
    x86emu_irq_info_t inf;
    const x86emu_irq_event_t ev = { 1, 0x40, 1 };

    TASK_CHECK(e != NULL);
    tr_load(e, 0x1000, code, sizeof code);
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);
    x86emu_set_code_handler(e, life_stop_code_cb);
    g_stop_fire = 1;

    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_STOP);
    TASK_CHECK(inf.delivered == 0);
    TASK_CHECK(inf.pending == 1);

    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_STOP);
    TASK_CHECK(inf.delivered == 0);
    TASK_CHECK(inf.pending == 1);

    x86emu_done(e);
    return 0;
}

static int case_life_legacy_default_off(void)
{
    /* Without x86emu_irq_enable() the original x86emu_run behaviour is
       unchanged: REP MOVSB and the real IVT/IRET path both work and
       no scheduler state exists. */
    {
        x86emu_t *e = tr_fresh();
        static const u8 code[] = { 0xf3,0xa4, 0xf4 };
        static const u8 src[4] = { 0x41,0x42,0x43,0x44 };
        TASK_CHECK(e != NULL);
        tr_load(e, 0x1000, code, sizeof code);
        tr_load(e, 0x2000, src, sizeof src);
        for(int i = 0; i < 4; i++) x86emu_write_byte(e, 0x3000 + i, 0);
        e->x86.R_SI = 0x2000; e->x86.R_DI = 0x3000; e->x86.R_CX = 4;
        e->max_instr = 64;
        unsigned rs = x86emu_run(e, X86EMU_RUN_MAX_INSTR);
        TASK_CHECK(rs == 0);
        TASK_CHECK(e->x86.mode & _MODE_HALTED);
        TASK_CHECK(e->x86.R_CX == 0);
        TASK_CHECK(x86emu_read_byte(e, 0x3000) == 0x41);
        TASK_CHECK(x86emu_read_byte(e, 0x3003) == 0x44);
        TASK_CHECK(e->irq == NULL);
        x86emu_done(e);
    }
    {
        x86emu_t *e = tr_fresh();
        static const u8 q[] = { 0xcd,0x30, 0xf4 };        /* INT 30; HLT */
        static const u8 h[] = { 0xb0,0x5a, 0xcf };        /* MOV AL,5A; IRET */
        TASK_CHECK(e != NULL);
        tr_load(e, 0x1000, q, sizeof q);
        tr_load(e, 0x4000, h, sizeof h);
        x86emu_write_word(e, 0x30 * 4, 0x4000);
        x86emu_write_word(e, 0x30 * 4 + 2, 0);
        e->max_instr = 64;
        unsigned rs = x86emu_run(e, X86EMU_RUN_MAX_INSTR);
        TASK_CHECK(rs == 0);
        TASK_CHECK(e->x86.R_AL == 0x5a);
        TASK_CHECK(e->x86.intr_stats[0x30] == 1);
        TASK_CHECK(e->irq == NULL);
        x86emu_done(e);
    }
    return 0;
}

static int case_life_int_not_masked(void)
{
    /*
     * An ordinary INT 0x30 (real IVT handler MOV AL,0x5A; IRET) and a
     * queued external IRQ both must be delivered: the pending software
     * interrupt owns its boundary first; the IRQ is offered after the
     * INT handler's IRET restores IF.  The IRQ recorder preserves AX,
     * so AL stays 0x5A.
     */
    static const u8 code[] = { 0xcd,0x30, 0xf4 };   /* INT 30; HLT */
    static const u8 ih[] = { 0xb0,0x5a, 0xcf };     /* MOV AL,0x5A; IRET */
    x86emu_t *e = tr_fresh();
    x86emu_irq_info_t inf;
    const x86emu_irq_event_t ev = { 1, 0x40, 1 };

    TASK_CHECK(e != NULL);
    tr_load(e, 0x1000, code, sizeof code);
    tr_load(e, 0x4800, ih, sizeof ih);
    x86emu_write_word(e, 0x30 * 4, 0x4800);
    x86emu_write_word(e, 0x30 * 4 + 2, 0);
    TASK_CHECK(tr_install_recorder(e, 0, 0x40, 0x3000) == 0);
    e->x86.R_FLG = 2 | FB_IF;
    TASK_CHECK(x86emu_irq_enable(e) == X86EMU_IRQ_OK);
    TASK_CHECK(x86emu_irq_add(e, &ev) == X86EMU_IRQ_OK);

    TASK_CHECK(x86emu_run_irq(e, (u64)-1, &inf) == X86EMU_IRQ_R_HALT);
    TASK_CHECK(e->x86.intr_stats[0x30] == 1);
    TASK_CHECK(e->x86.intr_stats[0x40] == 1);
    TASK_CHECK(e->x86.R_AL == 0x5a);
    TASK_CHECK(x86emu_read_word(e, 0x500a) == 1);   /* IRQ recorder hit */
    TASK_CHECK(x86emu_irq_pending(e) == 0);
    x86emu_done(e);
    return 0;
}

/*------------------------------- Case table -------------------------------*/

const struct task_case task_cases[] = {
    /* queue */
    { "queue", "order_due_then_enqueue",      case_queue_order },
    { "queue", "same_due_two_events",         case_queue_same_due_two },
    { "queue", "validation_and_atomic_batch", case_queue_validation },
    { "queue", "copied_in_event",            case_queue_copy_in },
    /* windows */
    { "windows", "sti_opens_window",           case_window_sti_one },
    { "windows", "sti_sti_no_refresh",        case_window_sti_sti },
    { "windows", "if0_suspends_and_resumes",  case_window_if0_suspends },
    { "windows", "isolated_mov_ss_window",    case_window_mov_ss },
    { "windows", "isolated_pop_ss_window",    case_window_pop_ss },
    { "windows", "chain_mov_ss_rejected",    case_window_chain_movss },
    { "windows", "chain_pop_ss_rejected",     case_window_chain_popss },
    { "windows", "sti_then_mov_ss_chain",     case_window_sti_then_movss },
    /* rep */
    { "rep", "minimal_due2_partial_copy",    case_rep_minimal_partial },
    { "rep", "sti_first_element_split_budget", case_rep_sti_split_compare },
    { "rep", "reverse_overlap_copy",         case_rep_reverse_overlap },
    { "rep", "all_five_string_ops",          case_rep_all_five_kinds },
    { "rep", "sizes_and_segment_override",   case_rep_sizes_override },
    { "rep", "repe_condition_return_next",   case_rep_repe_condition },
    /* lifecycle */
    { "lifecycle", "clone_independent_state", case_life_clone_independent },
    { "lifecycle", "reset_clears_queue",      case_life_reset_clears },
    { "lifecycle", "hlt_future_event_wake",   case_life_hlt_wake },
    { "lifecycle", "hlt_if0_wait_reason",     case_life_hlt_wait_if0 },
    { "lifecycle", "explicit_stop_not_woken", case_life_explicit_stop },
    { "lifecycle", "legacy_run_default_off",  case_life_legacy_default_off },
    { "lifecycle", "int_not_masked_by_irq",   case_life_int_not_masked },
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
