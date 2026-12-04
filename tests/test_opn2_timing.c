/*
 * test_opn2_timing.c - independent timer/CSM micro-cycle regression for
 * Nuked OPN2.
 *
 * The device under test is advanced only through its real public entry
 * points: OPN2_Reset, OPN2_Write, OPN2_Clock, OPN2_Read and OPN2_ReadIRQPin.
 * Expected timing comes from the independent datasheet-style ledger in
 * opn2_refmodel.h (no production function is copied or replayed for the
 * expected values). Test-only observation uses the read-only hooks in
 * opn2_probe.h; the library itself is untouched.
 *
 * On any failure the harness records the first event deviation (time,
 * expected/observed) and dumps the replayable register-write script.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ym3438.h"
#include "opn2_refmodel.h"
#include "opn2_probe.h"

#define MAX_SCRIPT_ENTRIES 512u
#define MAX_TRACE          (24u * 300u)
#define CH3_SLOT0          2u
static const unsigned ch3_slots[4] = { 2, 8, 14, 20 };

typedef struct {
    long      at;      /* absolute internal cycle at which the write is issued */
    Bit8u     port;
    Bit8u     value;
} script_entry_t;

typedef struct {
    script_entry_t e[MAX_SCRIPT_ENTRIES];
    unsigned       n;
} script_t;

static int g_failures;
static int g_checks;
static char g_fail_tag[64];
static long g_fail_t;
static char g_fail_detail[160];
static const script_t *g_active_script;

#define FAIL(tag, t, ...) do {                                            \
        g_checks++;                                                       \
        if (g_failures == 0) {                                            \
            snprintf(g_fail_tag, sizeof(g_fail_tag), "%s", (tag));        \
            g_fail_t = (t);                                               \
            snprintf(g_fail_detail, sizeof(g_fail_detail), __VA_ARGS__);  \
        }                                                                 \
        g_failures++;                                                     \
    } while (0)

#define CHECK(tag, t, cond, ...) do {                                     \
        g_checks++;                                                       \
        if (!(cond)) FAIL(tag, t, __VA_ARGS__);                           \
    } while (0)

static void script_add(script_t *s, long at, unsigned port, unsigned value)
{
    if (s->n >= MAX_SCRIPT_ENTRIES) {
        fprintf(stderr, "script overflow\n");
        exit(2);
    }
    s->e[s->n].at = at;
    s->e[s->n].port = (Bit8u)port;
    s->e[s->n].value = (Bit8u)value;
    s->n++;
}

static void dump_replay(const script_t *s)
{
    unsigned i;
    fprintf(stderr, "---- replayable register sequence (%u writes) ----\n", s->n);
    for (i = 0; i < s->n; i++)
        fprintf(stderr, "REPLAY t=%ld W(port=%u, value=0x%02x)\n",
                (long)s->e[i].at, s->e[i].port, s->e[i].value);
    fprintf(stderr, "---------------------------------------------------\n");
}

/* A run couples the real chip to the independent ledger over the same write
 * stream. The same stream can be delivered in host batches of different sizes
 * without changing any write's absolute time. */
typedef struct {
    ym3438_t     chip;
    ref_model_t  ref;
    long         t;
    Bit16s       out[2];
    /* per-clock trace of visible/audio state, for cross-batch comparison */
    Bit16s       audio_l[MAX_TRACE];
    Bit16s       audio_r[MAX_TRACE];
    Bit8u        status_a[MAX_TRACE];
    Bit8u        irq[MAX_TRACE];
    Bit8u        flag_a[MAX_TRACE];
    Bit8u        flag_b[MAX_TRACE];
    Bit8u        gate2[MAX_TRACE];
    Bit8u        koncsm[MAX_TRACE];
    unsigned     trace_len;
    unsigned     a_flag_events;   /* rising edges of latched timer A flag */
    unsigned     a_strobe_events; /* rising edges of the timer A overflow strobe */
    unsigned     b_flag_events;
    unsigned     csm_gate_rises;  /* rising edges across ch3 operators */
    unsigned     pgrst2_rises;    /* slot-2 phase-generator reset strobes */
    unsigned     irq_rises;
    long         first_a_flag_t;
    long         first_b_flag_t;
    long         first_irq_t;
} run_t;

static void run_init(run_t *r)
{
    memset(r, 0, sizeof(*r));
    OPN2_Reset(&r->chip);
    OPN2_SetChipType(ym3438_mode_ym2612 | ym3438_mode_readmode);
    ref_init(&r->ref);
    r->first_a_flag_t = r->first_b_flag_t = r->first_irq_t = -1;
}

/* advance the coupled pair to absolute time target, one internal cycle each */
static void run_advance(run_t *r, long target, int do_reads)
{
    while (r->t < target) {
        unsigned prev_af, prev_bf, prev_irq, prev_gate, prev_kc, prev_strobe;
        unsigned prev_pgrst;
        ref_step(&r->ref);
        prev_af = probe_a_flag(&r->chip);
        prev_bf = probe_b_flag(&r->chip);
        prev_irq = probe_irq(&r->chip);
        prev_gate = probe_gate(&r->chip, CH3_SLOT0);
        prev_kc = probe_koncsm(&r->chip);
        prev_strobe = probe_a_strobe(&r->chip);
        prev_pgrst = probe_pg_reset(&r->chip, CH3_SLOT0);

        OPN2_Clock(&r->chip, r->out);
        r->t++;

        if (probe_a_strobe(&r->chip) && !prev_strobe)
            r->a_strobe_events++;
        if (probe_a_flag(&r->chip) && !prev_af) {
            r->a_flag_events++;
            if (r->first_a_flag_t < 0) r->first_a_flag_t = r->t;
        }
        if (probe_b_flag(&r->chip) && !prev_bf) {
            r->b_flag_events++;
            if (r->first_b_flag_t < 0) r->first_b_flag_t = r->t;
        }
        if (probe_irq(&r->chip) && !prev_irq) {
            r->irq_rises++;
            if (r->first_irq_t < 0) r->first_irq_t = r->t;
        }
        if (probe_gate(&r->chip, CH3_SLOT0) && !prev_gate)
            r->csm_gate_rises++;
        if (probe_pg_reset(&r->chip, CH3_SLOT0) && !prev_pgrst)
            r->pgrst2_rises++;
        (void)prev_kc;

        if (r->trace_len < MAX_TRACE) {
            unsigned k = r->trace_len++;
            r->audio_l[k] = r->out[0];
            r->audio_r[k] = r->out[1];
            r->flag_a[k] = (Bit8u)probe_a_flag(&r->chip);
            r->flag_b[k] = (Bit8u)probe_b_flag(&r->chip);
            r->irq[k] = (Bit8u)probe_irq(&r->chip);
            r->gate2[k] = (Bit8u)probe_gate(&r->chip, CH3_SLOT0);
            r->koncsm[k] = (Bit8u)probe_koncsm(&r->chip);
            if (do_reads) {
                Bit8u s = (Bit8u)probe_status(&r->chip);
                OPN2_Read(&r->chip, 1); /* exercise both ports */
                r->status_a[k] = s;
            }
        }
    }
}

static void run_issue(run_t *r, long at, unsigned port, unsigned value)
{
    run_advance(r, at, 0);
    ref_write(&r->ref, at, port, value);
    OPN2_Write(&r->chip, port, value);
}

/* execute the whole script; entries are grouped into host batches of bsize */
static void run_script(run_t *r, const script_t *s, unsigned bsize)
{
    unsigned i = 0;
    while (i < s->n) {
        unsigned take = 0;
        while (take < bsize && i + take < s->n) {
            const script_entry_t *e = &s->e[i + take];
            run_issue(r, e->at, e->port, e->value);
            take++;
        }
        i += take;
    }
}

/* per-cycle comparison of every modelled timer/gate signal against the chip */
static void compare_coupled(run_t *r, long horizon, const char *tag)
{
    long t;
    for (t = 1; t <= horizon; t++) {
        run_advance(r, t, 0);
        if (probe_a_cnt(&r->chip) != (r->ref.a_cnt & 0x3ffu))
            FAIL(tag, t, "timerA cnt chip=%u ref=%u", probe_a_cnt(&r->chip),
                 r->ref.a_cnt & 0x3ffu);
        if (probe_b_cnt(&r->chip) != (r->ref.b_cnt & 0xffu))
            FAIL(tag, t, "timerB cnt chip=%u ref=%u", probe_b_cnt(&r->chip),
                 r->ref.b_cnt & 0xffu);
        if (probe_b_sub(&r->chip) != r->ref.b_sub)
            FAIL(tag, t, "timerB subcnt chip=%u ref=%u", probe_b_sub(&r->chip),
                 r->ref.b_sub);
        if (probe_a_strobe(&r->chip) != r->ref.a_ov)
            FAIL(tag, t, "timerA strobe chip=%u ref=%u",
                 probe_a_strobe(&r->chip), r->ref.a_ov);
        if (probe_b_strobe(&r->chip) != r->ref.b_ov)
            FAIL(tag, t, "timerB strobe chip=%u ref=%u",
                 probe_b_strobe(&r->chip), r->ref.b_ov);
        if (probe_a_flag(&r->chip) != r->ref.a_flag)
            FAIL(tag, t, "timerA flag chip=%u ref=%u",
                 probe_a_flag(&r->chip), r->ref.a_flag);
        if (probe_b_flag(&r->chip) != r->ref.b_flag)
            FAIL(tag, t, "timerB flag chip=%u ref=%u",
                 probe_b_flag(&r->chip), r->ref.b_flag);
        if (probe_irq(&r->chip) != ref_irq(&r->ref))
            FAIL(tag, t, "IRQ pin chip=%u ref=%u",
                 probe_irq(&r->chip), ref_irq(&r->ref));
        if (probe_busy(&r->chip) != r->ref.busy)
            FAIL(tag, t, "busy chip=%u ref=%u",
                 probe_busy(&r->chip), r->ref.busy);
        if (probe_a_load_latch(&r->chip) != r->ref.a_load_latch)
            FAIL(tag, t, "timerA load_latch chip=%u ref=%u",
                 probe_a_load_latch(&r->chip), r->ref.a_load_latch);
        if (probe_b_load_latch(&r->chip) != r->ref.b_load_latch)
            FAIL(tag, t, "timerB load_latch chip=%u ref=%u",
                 probe_b_load_latch(&r->chip), r->ref.b_load_latch);
        if (probe_koncsm(&r->chip) != r->ref.koncsm)
            FAIL(tag, t, "mode_kon_csm chip=%u ref=%u",
                 probe_koncsm(&r->chip), r->ref.koncsm);
        {
            unsigned k;
            for (k = 0; k < 4; k++) {
                unsigned slot = ch3_slots[k];
                if (probe_gate(&r->chip, slot) != r->ref.gate[slot])
                    FAIL(tag, t, "ch3 slot%u gate chip=%u ref=%u", slot,
                         probe_gate(&r->chip, slot), r->ref.gate[slot]);
            }
        }
        if (g_failures) return;
    }
}

static const ref_event_t *ref_first(const run_t *r, unsigned kind)
{
    unsigned i;
    for (i = 0; i < r->ref.nev; i++)
        if (r->ref.ev[i].kind == kind)
            return &r->ref.ev[i];
    return NULL;
}

static const ref_event_t *ref_nth(const run_t *r, unsigned kind, unsigned n)
{
    unsigned i, seen = 0;
    for (i = 0; i < r->ref.nev; i++) {
        if (r->ref.ev[i].kind == kind) {
            if (seen == n) return &r->ref.ev[i];
            seen++;
        }
    }
    return NULL;
}

/* ---- script builders --------------------------------------------------- */

/* standard address/data pair, returns time after the pair has been issued */
static long emit_reg(script_t *s, long t, unsigned addr, unsigned value)
{
    script_add(s, t, 0, addr);
    script_add(s, t + 2, 1, value);
    return t + 4;
}

static void build_timer_a_short(script_t *s, unsigned r_hi, unsigned r_lo)
{
    long t = 0;
    t = emit_reg(s, t, 0x24, r_hi);
    t = emit_reg(s, t, 0x25, r_lo);
    t = emit_reg(s, t, 0x27, 0x05); /* A load + IRQ enable */
}

/* T1: shortest Timer A period, full ledger correlation */
static int test_timer_a_shortest(void)
{
    script_t s;
    run_t r;
    const ref_event_t *edge, *reload, *ov, *flag, *irq;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    build_timer_a_short(&s, 0xff, 0x03); /* R = 0x3ff: one frame per overflow */
    run_init(&r);
    run_script(&r, &s, 1);
    compare_coupled(&r, 24 * 12, "TA_EDGE_TIME");

    edge = ref_first(&r, REF_EV_A_LOAD_EDGE);
    reload = ref_first(&r, REF_EV_A_RELOAD);
    ov = ref_first(&r, REF_EV_A_OVERFLOW);
    flag = ref_first(&r, REF_EV_A_FLAG);
    irq = ref_first(&r, REF_EV_IRQ_RISE);
    CHECK("TA_EDGE_TIME", edge ? edge->t : -1, edge && edge->t == 27,
          "load edge t=%ld", edge ? edge->t : -1);
    CHECK("TA_RELOAD_TIME", reload ? reload->t : -1, reload && reload->t == 28,
          "first reload t=%ld", reload ? reload->t : -1);
    CHECK("TA_OVERFLOW_TIME", ov ? ov->t : -1, ov && ov->t == 50,
          "first overflow strobe t=%ld", ov ? ov->t : -1);
    CHECK("TA_FLAG_TIME", flag ? flag->t : -1, flag && flag->t == 51,
          "flag latched one frame after strobe t=%ld", flag ? flag->t : -1);
    CHECK("TA_IRQ_TIME", irq ? irq->t : -1, irq && irq->t == 51,
          "IRQ pin first change t=%ld", irq ? irq->t : -1);
    CHECK("TA_FIRST_FLAG_CHIP", r.first_a_flag_t, r.first_a_flag_t == 51,
          "chip first A flag t=%ld", r.first_a_flag_t);
    CHECK("TA_FIRST_IRQ_CHIP", r.first_irq_t, r.first_irq_t == 51,
          "chip first IRQ t=%ld", r.first_irq_t);
    /* one strobe per frame afterwards: no missed/doubled overflows. Overflow
     * frames are 2..11 inside the 12-frame horizon => ten strobes; the flag is
     * level-latched so it produces exactly one rising edge. */
    {
        unsigned n_strobe = 0, n_flag = 0, i;
        for (i = 0; i < r.ref.nev; i++) {
            if (r.ref.ev[i].kind == REF_EV_A_OVERFLOW) n_strobe++;
            if (r.ref.ev[i].kind == REF_EV_A_FLAG) n_flag++;
        }
        CHECK("TA_OVERFLOW_COUNT", r.t, n_strobe == 10
              && r.a_strobe_events == 10 && r.a_flag_events == 1
              && n_flag == 1, "strobes=%u chip strobes=%u chip flag rises=%u "
              "ledger flags=%u", n_strobe, r.a_strobe_events,
              r.a_flag_events, n_flag);
    }
    /* status byte encoding: bit0 = A, bit7 = busy after the data write lands */
    {
        run_t q;
        run_init(&q);
        run_script(&q, &s, 1);
        run_advance(&q, 40, 1);
        /* data write issued at t=10 commits at t=11; busy drives bit7 at t=12 */
        CHECK("TA_STATUS_BUSY", q.t, (q.status_a[11] & 0x80u) != 0,
              "status@t12=0x%02x", q.status_a[11]);
        run_advance(&q, 52, 1);
        CHECK("TA_STATUS_FLAG", q.t, (q.status_a[50] & 0x01u) != 0
              && (q.status_a[50] & 0x02u) == 0, "status@t51=0x%02x",
              q.status_a[50]);
    }
    return g_failures == 0;
}

/* T2: near-longest Timer A period (R = 0 -> 1024 frames) */
static int test_timer_a_longest(void)
{
    script_t s;
    run_t r;
    const ref_event_t *edge, *ov, *flag;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    build_timer_a_short(&s, 0x00, 0x00);
    run_init(&r);
    run_script(&r, &s, 1);
    compare_coupled(&r, 24 * 1030, "TA_LONG");
    edge = ref_first(&r, REF_EV_A_LOAD_EDGE);
    ov = ref_first(&r, REF_EV_A_OVERFLOW);
    flag = ref_first(&r, REF_EV_A_FLAG);
    /* General first-overflow frame with a load edge on frame 1 (t=27):
     * F_ov = F_edge + (1024 - R). With R=0 that is frame 1025; the strobe is
     * the frame's phase-1 clock (24*F+2), the flag the phase-2 clock (+1). */
    CHECK("TA_LONG_EDGE", edge ? edge->t : -1, edge && edge->t == 27,
          "edge t=%ld", edge ? edge->t : -1);
    CHECK("TA_LONG_OVERFLOW", ov ? ov->t : -1,
          ov && ov->t == (long)(24 * 1025 + 2), "overflow t=%ld",
          ov ? ov->t : -1);
    CHECK("TA_LONG_FLAG", flag ? flag->t : -1,
          flag && flag->t == (long)(24 * 1025 + 3), "flag t=%ld",
          flag ? flag->t : -1);
    CHECK("TA_LONG_CHIP", r.first_a_flag_t,
          r.first_a_flag_t == (long)(24 * 1025 + 3), "chip flag t=%ld",
          r.first_a_flag_t);
    return g_failures == 0;
}

/* T3: rewrite the period while the counter is running, before any reload.
 * A sparse old period makes the two overflows distinguishable: the running
 * counter keeps the old period until its first overflow, reloads the new
 * period one frame later, and only then runs the new (long) period. */
static int test_rewrite_before_reload(void)
{
    script_t s;
    run_t r;
    const ref_event_t *edge, *ov1, *ov2;
    long t = 0;
    long f_edge, f_ov1, f_ov2;
    const unsigned r_old = ((0xfeu << 2) & 0x3ffu) | 0x02u; /* 10-bit period */
    const unsigned r_new = 0;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    /* R_old = 1018: first overflow 1024-1018 = 6 frames after the load edge */
    t = emit_reg(&s, t, 0x24, 0xfe);
    t = emit_reg(&s, t, 0x25, 0x02);
    t = emit_reg(&s, t, 0x27, 0x05);
    /* rewrite to R_new = 0 at frame 4, long before the first overflow */
    t = emit_reg(&s, 24 * 4, 0x24, 0x00);
    t = emit_reg(&s, t, 0x25, 0x00);
    run_init(&r);
    run_script(&r, &s, 1);
    edge = ref_first(&r, REF_EV_A_LOAD_EDGE);
    CHECK("TA_REWRITE_EDGE", edge ? edge->t : -1, edge != NULL, "edge");
    f_edge = edge ? (edge->t - 3) / 24 : -1;
    /* datasheet equation: F_ov = F_edge + (1024 - R) */
    f_ov1 = f_edge + (1024 - (long)r_old);
    /* validate every cycle up to the first overflow's strobe and flag clocks */
    run_advance(&r, 24 * f_ov1 + 2, 0);
    compare_coupled(&r, 24 * f_ov1 + 2, "TA_REWRITE");
    CHECK("TA_REWRITE_CHIP_STROBE", r.t, probe_a_strobe(&r.chip) == 1
          && probe_a_flag(&r.chip) == 0, "strobe before flag");
    run_advance(&r, 24 * f_ov1 + 3, 0);
    CHECK("TA_REWRITE_CHIP_FLAG", r.t, probe_a_flag(&r.chip) == 1
          && probe_irq(&r.chip) == 1, "flag/IRQ one clock later");
    ov1 = ref_first(&r, REF_EV_A_OVERFLOW);
    CHECK("TA_REWRITE_FIRST_OV", ov1 ? ov1->t : -1,
          ov1 && ov1->t == 24 * f_ov1 + 2,
          "first overflow on OLD period t=%ld expect %ld (R_old=%u)",
          ov1 ? ov1->t : -1, 24 * f_ov1 + 2, r_old);
    /* continue the same run through the new (long) period to its overflow */
    f_ov2 = f_ov1 + (1024 - (long)r_new);
    compare_coupled(&r, 24 * (f_ov2 + 1), "TA_REWRITE");
    /* reload of R_new happens at phase 3 of the overflow frame itself, so the
     * next overflow is (1024 - R_new) frames after the first one */
    ov2 = ref_nth(&r, REF_EV_A_OVERFLOW, 1);
    CHECK("TA_REWRITE_SECOND_OV", ov2 ? ov2->t : -1,
          ov2 && ov2->t == 24 * f_ov2 + 2,
          "second overflow on NEW period t=%ld expect %ld",
          ov2 ? ov2->t : -1, 24 * f_ov2 + 2);
    return g_failures == 0;
}

/* T4: split high/low byte updates. With the shortest period the counter
 * auto-reloads every frame; after only the low byte changes, the first reload
 * following the write commit must carry the assembled 10-bit period. */
static int test_split_byte_update(void)
{
    script_t s;
    run_t r;
    long t = 0;
    long rewrite_commit;
    unsigned observed_reload = 0;
    const ref_event_t *rel = NULL;
    unsigned i;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x03); /* 0x3ff */
    t = emit_reg(&s, t, 0x27, 0x05);
    /* after several overflows, change only the low two bits (0x25): R 0x3ff->
     * 0x3fc. The pair issues at t=192(addr)/194(data); data commits at 195. */
    t = emit_reg(&s, 24 * 8, 0x25, 0x00);
    rewrite_commit = 195;
    run_init(&r);
    run_script(&r, &s, 1);
    /* stop the coupled pair exactly on the first new-period reload (t=196) so
     * the chip counter can be sampled at that clock */
    compare_coupled(&r, 196, "TA_SPLIT");
    /* the high byte 0xff is untouched, so the assembled period is 0x3fc. The
     * data commits at frame-8 phase 3 (t=195); the counter's next load-latch
     * clock is phase 3 of the same frame and already sees the new register, so
     * the first 0x3fc reload lands at t=196. */
    for (i = 0; i < r.ref.nev; i++) {
        if (r.ref.ev[i].kind == REF_EV_A_RELOAD
            && r.ref.ev[i].t > rewrite_commit
            && r.ref.ev[i].a == 0x3fc) {
            rel = &r.ref.ev[i];
            break;
        }
    }
    CHECK("TA_SPLIT_RELOAD", rel ? rel->t : -1, rel && rel->a == 0x3fc
          && rel->t == 196, "first 0x3fc reload t=%ld period=%u",
          rel ? rel->t : -1, rel ? rel->a : 0xffff);
    /* directly observe the chip counter at the predicted reload clock */
    if (rel) {
        run_advance(&r, rel->t, 0);
        observed_reload = probe_a_cnt(&r.chip);
        CHECK("TA_SPLIT_CHIP_CNT", rel->t, observed_reload == 0x3fc,
              "chip cnt after reload=%u", observed_reload);
    }
    /* continue the coupled run through the four-frame period */
    compare_coupled(&r, 24 * 14, "TA_SPLIT");
    /* and the next overflow spacing now reflects four frames, not one */
    if (rel) {
        const ref_event_t *next_ov = NULL;
        long f_rel = (rel->t - 4) / 24;
        for (i = 0; i < r.ref.nev; i++)
            if (r.ref.ev[i].kind == REF_EV_A_OVERFLOW
                && r.ref.ev[i].t >= rel->t) {
                next_ov = &r.ref.ev[i];
                break;
            }
        CHECK("TA_SPLIT_NEXT_OV", next_ov ? next_ov->t : -1,
              next_ov && next_ov->t == 24 * (f_rel + 4) + 2,
              "next overflow t=%ld reload frame=%ld",
              next_ov ? next_ov->t : -1, f_rel);
    }
    return g_failures == 0;
}

/* T5: toggle load/enable around overflow; enable gates only the latched flag */
static int test_load_enable_boundary(void)
{
    script_t s;
    run_t r;
    long t = 0;
    const ref_event_t *flag;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x03);
    t = emit_reg(&s, t, 0x27, 0x01); /* load only, IRQ enable off */
    t = emit_reg(&s, 24 * 4, 0x27, 0x05); /* enable on, load stays */
    run_init(&r);
    run_script(&r, &s, 1);
    /* sample the frame-4 phase-1 strobe while enable is still off, before the
     * long coupled comparison runs past it */
    run_advance(&r, 98, 0);
    CHECK("TA_ENABLE_CHIP_MASKED", r.t, probe_a_strobe(&r.chip) == 1
          && probe_a_flag(&r.chip) == 0 && probe_irq(&r.chip) == 0,
          "strobe present but flag/IRQ masked");
    compare_coupled(&r, 24 * 10, "TA_ENABLE");
    /* strobes still fire while enable is off; no flag/IRQ is latched. The
     * enable write commits at frame-4 phase 3 (t=99), so the phase-1 strobes
     * of frames 2, 3 and 4 are all masked: three strobes, zero early flags. */
    {
        unsigned strobes_before = 0, flags_before = 0, i;
        for (i = 0; i < r.ref.nev; i++) {
            if (r.ref.ev[i].kind == REF_EV_A_OVERFLOW && r.ref.ev[i].t < 99)
                strobes_before++;
            if (r.ref.ev[i].kind == REF_EV_A_FLAG && r.ref.ev[i].t < 99)
                flags_before++;
        }
        CHECK("TA_ENABLE_STROBES", r.t, strobes_before == 3 && flags_before == 0,
              "masked strobes=%u early flags=%u", strobes_before, flags_before);
    }
    flag = ref_first(&r, REF_EV_A_FLAG);
    CHECK("TA_ENABLE_FLAG_DELAYED", flag ? flag->t : -1,
          flag && flag->t >= 24 * 4, "first flag only after enable t=%ld",
          flag ? flag->t : -1);
    CHECK("TA_ENABLE_CHIP", r.first_a_flag_t,
          r.first_a_flag_t == (flag ? flag->t : -2),
          "chip flag t=%ld ref=%ld", r.first_a_flag_t,
          flag ? flag->t : -1);

    /* load off freezes the counter; a fresh load edge reloads it */
    memset(&s, 0, sizeof(s));
    t = 0;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x03);
    t = emit_reg(&s, t, 0x27, 0x05);
    t = emit_reg(&s, 24 * 4, 0x27, 0x04); /* load off, enable on */
    t = emit_reg(&s, 24 * 8, 0x27, 0x05); /* load edge again */
    run_init(&r);
    run_script(&r, &s, 1);
    {
        const ref_event_t *rearm = NULL;
        const ref_event_t *reload = NULL;
        unsigned frozen;
        unsigned i;
        /* counting stops after load is released: sample inside the load-off
         * window (frames 7 and 8) and require an identical counter */
        run_advance(&r, 24 * 7, 0);
        frozen = probe_a_cnt(&r.chip);
        run_advance(&r, 24 * 8 - 1, 0);
        CHECK("TA_LOAD_FREEZE", r.t, probe_a_cnt(&r.chip) == frozen,
              "cnt held at %u while load off", frozen);
        /* advance to the second load edge (frame 9 phase 2, t=219) and the
         * reload one clock later; the ledger logs both */
        run_advance(&r, 24 * 9 + 3, 0);
        compare_coupled(&r, 24 * 9 + 3, "TA_LOAD_TOGGLE");
        for (i = 0; i < r.ref.nev; i++) {
            if (r.ref.ev[i].kind == REF_EV_A_LOAD_EDGE)
                rearm = &r.ref.ev[i];
            if (r.ref.ev[i].kind == REF_EV_A_RELOAD)
                reload = &r.ref.ev[i];
        }
        CHECK("TA_LOAD_REARM_EDGE", rearm ? rearm->t : -1,
              rearm && rearm->t == 24 * 9 + 3, "rearm edge t=%ld",
              rearm ? rearm->t : -1);
        /* at the edge clock the chip raises the load latch; the period reload
         * completes on the very next clock and the ledger records it */
        CHECK("TA_LOAD_REARM_LATCH", r.t,
              probe_a_load_latch(&r.chip) == 1, "load latch at edge");
        if (rearm) {
            run_advance(&r, rearm->t + 1, 0);
            for (i = 0; i < r.ref.nev; i++)
                if (r.ref.ev[i].kind == REF_EV_A_RELOAD
                    && r.ref.ev[i].t == rearm->t + 1)
                    reload = &r.ref.ev[i];
            CHECK("TA_LOAD_REARM", r.t, reload != NULL
                  && reload->a == 0x3ff, "reload t=%ld period=%u",
                  reload ? reload->t : -1, reload ? reload->a : 0xffff);
        }
    }
    compare_coupled(&r, 24 * 12, "TA_LOAD_TOGGLE");
    return g_failures == 0;
}

/* T6: flag clear adjacent to a fresh overflow: one clear, one re-set, nothing
 * lost or doubled. */
static int test_clear_adjacent_overflow(void)
{
    script_t s;
    run_t r;
    long t = 0;
    const ref_event_t *clr, *flag2;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x03); /* overflow every frame */
    t = emit_reg(&s, t, 0x27, 0x05);
    /* issue a reset (bit4) so it commits one clock before a phase-2 flag set */
    script_add(&s, 24 * 6 + 1, 0, 0x27);
    script_add(&s, 24 * 6 + 3, 1, 0x15);
    run_init(&r);
    run_script(&r, &s, 1);
    compare_coupled(&r, 24 * 12, "TA_CLEAR_ADJ");
    clr = ref_first(&r, REF_EV_A_FLAG_CLEAR);
    flag2 = ref_nth(&r, REF_EV_A_FLAG, 1);
    CHECK("TA_CLEAR_HAPPENED", clr ? clr->t : -1, clr != NULL,
          "clear event missing");
    CHECK("TA_CLEAR_BEFORE_RESET", clr ? clr->t : -1,
          clr && clr->t >= 24 * 6, "clear t=%ld", clr ? clr->t : -1);
    CHECK("TA_RESET_SELF_CLEARS", r.t, r.ref.a_reset == 0,
          "reset bit is one-shot");
    /* the very next overflow must re-latch the flag */
    CHECK("TA_CLEAR_RESET_NEXT", flag2 ? flag2->t : -1,
          flag2 && flag2->t > (clr ? clr->t : 0)
          && flag2->t - (clr ? clr->t : 0) <= 24,
          "re-set t=%ld after clear", flag2 ? flag2->t : -1);
    return g_failures == 0;
}

/* T7: Timer B divider, shortest and a mid period */
static int test_timer_b(void)
{
    script_t s;
    run_t r;
    const ref_event_t *edge, *ov, *flag;
    long t = 0;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x26, 0x00);      /* R = 0: 256 divider carries */
    t = emit_reg(&s, t, 0x27, 0x0a);      /* B load + enable */
    run_init(&r);
    run_script(&r, &s, 1);
    compare_coupled(&r, 24L * 4097, "TB_SUBCARRY");
    edge = ref_first(&r, REF_EV_B_LOAD_EDGE);
    ov = ref_first(&r, REF_EV_B_OVERFLOW);
    flag = ref_first(&r, REF_EV_B_FLAG);
    /* The 16-way sub-divider free-runs from reset and first wraps on frame 15
     * (t=362). Its 256th carry lands on frame 4095; the strobe is that frame's
     * phase-1 clock (24*F+2) and the flag is latched one clock later (+3). */
    CHECK("TB_EDGE_TIME", edge ? edge->t : -1, edge && edge->t == 27,
          "load edge t=%ld", edge ? edge->t : -1);
    CHECK("TB_OVERFLOW_TIME", ov ? ov->t : -1,
          ov && ov->t == 24L * 4095 + 2, "overflow t=%ld",
          ov ? ov->t : -1);
    CHECK("TB_FLAG_TIME", flag ? flag->t : -1,
          flag && flag->t == 24L * 4095 + 3, "flag t=%ld",
          flag ? flag->t : -1);
    CHECK("TB_CHIP_FLAG", r.first_b_flag_t,
          r.first_b_flag_t == 24L * 4095 + 3, "chip flag t=%ld",
          r.first_b_flag_t);
    /* status bit1 encodes B and drives the shared IRQ. Read the status port at
     * the exact flag clock rather than through the bounded per-clock trace. */
    {
        run_t q;
        unsigned st;
        run_init(&q);
        run_script(&q, &s, 1);
        run_advance(&q, 24L * 4095 + 3, 0);
        st = probe_status(&q.chip);
        CHECK("TB_STATUS_BIT", q.t,
              (st & 0x02u) != 0 && (st & 0x01u) == 0,
              "status=0x%02x", st);
        CHECK("TB_STATUS_IRQ", q.t, probe_irq(&q.chip) == 1,
              "IRQ pin from timer B");
    }

    /* mid period: R=0x80 -> 128 carries; carries occupy frames 15+16n, so the
     * 128th lands on frame 2047. */
    memset(&s, 0, sizeof(s));
    t = 0;
    t = emit_reg(&s, t, 0x26, 0x80);
    t = emit_reg(&s, t, 0x27, 0x0a);
    run_init(&r);
    run_script(&r, &s, 1);
    compare_coupled(&r, 24L * 2060, "TB_MID");
    ov = ref_first(&r, REF_EV_B_OVERFLOW);
    CHECK("TB_MID_OVERFLOW", ov ? ov->t : -1,
          ov && ov->t == 24L * 2047 + 2, "mid overflow t=%ld",
          ov ? ov->t : -1);
    return g_failures == 0;
}

/* T8: reading status must not change any future counter/audio behaviour */
static int test_read_has_no_side_effect(void)
{
    script_t s;
    run_t rd, quiet;
    long t = 0;
    unsigned i, mism = 0;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x03);
    t = emit_reg(&s, t, 0x27, 0x05);
    t = emit_reg(&s, t, 0x30 + 2, 0x01);
    t = emit_reg(&s, t, 0x40 + 2, 0x20);
    t = emit_reg(&s, t, 0x50 + 2, 0x1f);
    t = emit_reg(&s, t, 0x80 + 2, 0x0f);
    t = emit_reg(&s, t, 0xa4, 0x45);
    t = emit_reg(&s, t, 0xa0, 0x00);
    t = emit_reg(&s, t, 0xb0 + 2, 0x00);
    t = emit_reg(&s, t, 0xb4 + 2, 0xc0);
    t = emit_reg(&s, t, 0x28, 0xf2);
    run_init(&rd);
    run_init(&quiet);
    run_script(&rd, &s, 1);
    run_script(&quiet, &s, 1);
    run_advance(&rd, 24 * 300, 1);
    run_advance(&quiet, 24 * 300, 0);
    CHECK("READ_TRACE_LEN", rd.t, rd.trace_len == quiet.trace_len, "len");
    for (i = 0; i < rd.trace_len && i < quiet.trace_len; i++) {
        if (rd.audio_l[i] != quiet.audio_l[i] || rd.audio_r[i] != quiet.audio_r[i]
            || rd.flag_a[i] != quiet.flag_a[i] || rd.irq[i] != quiet.irq[i])
            mism++;
    }
    CHECK("READ_NO_SIDE_EFFECT", rd.t, mism == 0,
          "read-vs-quiet mismatches=%u", mism);
    return g_failures == 0;
}

/* T9: the same register stream split into different host batch sizes must be
 * cycle identical, with no missed overflow or doubled attack. */
static int test_batching(void)
{
    static const unsigned batches[] = { 1, 2, 3, 5, 13 };
    script_t s;
    run_t runs[5];
    long t = 0;
    unsigned b, i, mism = 0;
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x00); /* R = 0x3fc: four-frame pulse spacing */
    t = emit_reg(&s, t, 0x27, 0x85); /* CSM + load + enable */
    t = emit_reg(&s, t + 24 * 30, 0x27, 0x05); /* CSM off later */
    for (b = 0; b < 5; b++) {
        run_init(&runs[b]);
        run_script(&runs[b], &s, batches[b]);
        run_advance(&runs[b], 24 * 60, 0);
    }
    for (b = 1; b < 5; b++) {
        if (runs[b].trace_len != runs[0].trace_len) {
            FAIL("BATCH_LEN", runs[b].t, "batch %u len %u vs %u", batches[b],
                 runs[b].trace_len, runs[0].trace_len);
            continue;
        }
        for (i = 0; i < runs[0].trace_len; i++) {
            if (runs[b].audio_l[i] != runs[0].audio_l[i]
                || runs[b].audio_r[i] != runs[0].audio_r[i]
                || runs[b].flag_a[i] != runs[0].flag_a[i]
                || runs[b].gate2[i] != runs[0].gate2[i]
                || runs[b].koncsm[i] != runs[0].koncsm[i])
                mism++;
        }
    }
    CHECK("BATCH_IDENTICAL", runs[0].t, mism == 0, "trace mismatches=%u", mism);
    /* derive the concrete expected counts from the independent ledger of the
     * first run, then require every batch (and the chip) to match exactly: a
     * dropped overflow or a doubled attack changes one of these numbers. */
    {
        unsigned expect_pulses = 0, expect_strobes = 0, i;
        for (i = 0; i < runs[0].ref.nev; i++) {
            if (runs[0].ref.ev[i].kind == REF_EV_CSM_PULSE
                && runs[0].ref.ev[i].a == 1)
                expect_pulses++;
            if (runs[0].ref.ev[i].kind == REF_EV_A_OVERFLOW)
                expect_strobes++;
        }
        CHECK("BATCH_LEDGER_NONEMPTY", runs[0].t,
              expect_pulses >= 6 && expect_strobes >= 6,
              "ledger pulses=%u strobes=%u", expect_pulses, expect_strobes);
        for (b = 0; b < 5; b++) {
            CHECK("BATCH_OVERFLOW_COUNT", runs[b].t,
                  runs[b].a_strobe_events == expect_strobes,
                  "batch %u strobes=%u expect=%u", batches[b],
                  runs[b].a_strobe_events, expect_strobes);
            CHECK("BATCH_ATTACK_COUNT", runs[b].t,
                  runs[b].csm_gate_rises == expect_pulses,
                  "batch %u gate rises=%u expect=%u", batches[b],
                  runs[b].csm_gate_rises, expect_pulses);
        }
    }
    return g_failures == 0;
}

/* ---- CSM sound material (generated entirely in C, no audio device) ------ */

/* Slot/channel registers are matched against the time-multiplexed pipeline: a
 * data write must stay on the bus for a full frame so the target slot is
 * visited while it is latched. Global timer/mode registers have no such window
 * and can use the fast emitter. */
static long emit_reg_slow(script_t *s, long t, unsigned addr, unsigned value)
{
    script_add(s, t, 0, addr);
    script_add(s, t + 24, 1, value);
    return t + 48;
}

static long emit_ch3_tone(script_t *s, long t)
{
    static const unsigned opreg[4] = { 2, 8, 14, 20 };
    unsigned k;
    for (k = 0; k < 4; k++) {
        unsigned slot = opreg[k];
        t = emit_reg_slow(s, t, 0x30 + slot, 0x01);      /* MULTI 1, DT 0 */
        t = emit_reg_slow(s, t, 0x40 + slot, k == 3 ? 0x10 : 0x20);
        t = emit_reg_slow(s, t, 0x50 + slot, 0x1f);      /* instant attack */
        t = emit_reg_slow(s, t, 0x60 + slot, 0x00);
        t = emit_reg_slow(s, t, 0x70 + slot, 0x00);
        t = emit_reg_slow(s, t, 0x80 + slot, 0x0f);
    }
    /* channel 3 frequency lives at A2 (fnum low) and A6 (block + fnum high) */
    t = emit_reg_slow(s, t, 0xa6, 0x65);
    t = emit_reg_slow(s, t, 0xa2, 0xf0);
    t = emit_reg_slow(s, t, 0xb0 + 2, 0x00);             /* algorithm 0 */
    t = emit_reg_slow(s, t, 0xb4 + 2, 0xc0);             /* both pans on */
    return t;
}

/* AC-coupled audio energy: subtract each channel's own mean so the YM2612
 * idle DC baseline (a constant output when no voice sounds) contributes zero.
 * A silent, flat trace therefore has exactly zero energy. */
static long audio_ac_energy(const run_t *r, long from, long to,
                            unsigned *dev_samples)
{
    long i, n = 0, suml = 0, sumr = 0, ac = 0;
    double meanl, meanr;
    if (from < 0) from = 0;
    for (i = from; i < to && i < (long)r->trace_len; i++) {
        suml += r->audio_l[i];
        sumr += r->audio_r[i];
        n++;
    }
    if (n == 0) { if (dev_samples) *dev_samples = 0; return 0; }
    meanl = (double)suml / n;
    meanr = (double)sumr / n;
    for (i = from; i < to && i < (long)r->trace_len; i++) {
        double dl = (double)r->audio_l[i] - meanl;
        double dr = (double)r->audio_r[i] - meanr;
        ac += (long)(dl * dl) + (long)(dr * dr);
        if (dev_samples && (dl != 0.0 || dr != 0.0))
            (*dev_samples)++;
    }
    return ac;
}

/* T10: CSM auto key-on, manual attack, CSM-off silence, mode switching */
static int test_csm_sound(void)
{
    script_t s;
    run_t csm, mon, manual, nocsm;
    long t;
    unsigned k;
    const ref_event_t *pulse, *gate, *pgr;

    /* CSM run: four-frame Timer A period gates channel 3 repeatedly */
    memset(&s, 0, sizeof(s));
    g_active_script = &s;
    t = emit_ch3_tone(&s, 0);
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x00);                  /* R = 0x3fc */
    t = emit_reg(&s, t, 0x27, 0x85);                  /* CSM + load + enable */
    /* full per-cycle ledger/chip correlation over the whole CSM horizon */
    run_init(&csm);
    run_script(&csm, &s, 1);
    compare_coupled(&csm, 24 * 240, "CSM_COUPLED");
    /* a second, monotonic run lets us sample one-clock pipeline signals (phase
     * reset, gate) exactly at their predicted clocks */
    run_init(&mon);
    run_script(&mon, &s, 1);

    /* ledger gives each operator's gated micro-cycles; check the real
     * pipeline's phase reset, envelope and physical outputs against them. */
    pulse = ref_first(&csm, REF_EV_CSM_PULSE);
    CHECK("CSM_PULSE_TIME", pulse ? pulse->t : -1,
          pulse && pulse->a == 1 && pulse->t >= 0,
          "first CSM pulse t=%ld", pulse ? pulse->t : -1);
    {
        long pulse_t = pulse ? pulse->t : -1;
    for (k = 0; k < 4; k++) {
        unsigned slot = ch3_slots[k];
        long g_on, pr_t;
        unsigned saw_attack = 0;
        long scan;
        gate = NULL;
        {
            unsigned i;
            for (i = 0; i < csm.ref.nev; i++)
                if (csm.ref.ev[i].kind == REF_EV_CSM_GATE
                    && csm.ref.ev[i].a == slot && csm.ref.ev[i].b == 1) {
                    gate = &csm.ref.ev[i];
                    break;
                }
        }
        g_on = gate ? gate->t : -1;
        /* the pulse reaches slot 2 on its own phase-2 clock and the remaining
         * operators six internal cycles apart through the pipeline */
        CHECK("CSM_GATE_ON_TIME", g_on, g_on == pulse_t + 6 * k,
              "slot%u gate on t=%ld base=%ld", slot, g_on, pulse_t);
        pgr = NULL;
        {
            unsigned i;
            for (i = 0; i < csm.ref.nev; i++)
                if (csm.ref.ev[i].kind == REF_EV_PG_RESET
                    && csm.ref.ev[i].a == slot) {
                    pgr = &csm.ref.ev[i];
                    break;
                }
        }
        pr_t = pgr ? pgr->t : -1;
        CHECK("CSM_PHASE_RESET_TIME", pr_t, pr_t == g_on + 2,
              "slot%u phase reset t=%ld", slot, pr_t);
        /* observe the real monotonic pipeline: the phase-reset strobe is
         * asserted exactly two clocks after the gated key-on */
        run_advance(&mon, g_on + 2, 0);
        CHECK("CSM_CHIP_PGRESET", mon.t, probe_pg_reset(&mon.chip, slot) == 1,
              "slot%u pg_reset", slot);
        /* the envelope generator enters the attack state within the pulse; the
         * absolute level depends on global EG pipeline latency, so the state
         * transition (release -> attack) is the stable observation */
        for (scan = g_on; scan <= g_on + 6; scan++) {
            run_advance(&mon, scan, 0);
            if (probe_eg_state(&mon.chip, slot) == 0)
                saw_attack = 1;
        }
        CHECK("CSM_CHIP_ATTACK", g_on, saw_attack == 1,
              "slot%u never entered attack state", slot);
        /* the gate closes exactly one frame after it opened */
        {
            const ref_event_t *gfall = NULL;
            unsigned i;
            for (i = 0; i < csm.ref.nev; i++)
                if (csm.ref.ev[i].kind == REF_EV_CSM_GATE
                    && csm.ref.ev[i].a == slot && csm.ref.ev[i].b == 0) {
                    gfall = &csm.ref.ev[i];
                    break;
                }
            CHECK("CSM_GATE_FALL_TIME", gfall ? gfall->t : -1,
                  gfall && gfall->t == g_on + 24,
                  "slot%u gate off t=%ld", slot, gfall ? gfall->t : -1);
            if (gfall) {
                run_advance(&mon, gfall->t, 0);
                CHECK("CSM_CHIP_GATE_OFF", mon.t,
                      probe_gate(&mon.chip, slot) == 0
                      && probe_csm_flag(&mon.chip, slot) == 0,
                      "slot%u gate still high", slot);
            }
        }
    }
    }
    /* repeated attacks: each CSM pulse drives one slot-2 gate rising edge; the
     * ledger pulse count and the observed chip count must agree, proving no
     * pulse is dropped or turned into a double attack. */
    {
        unsigned ledger_pulses = 0, i;
        for (i = 0; i < csm.ref.nev; i++)
            if (csm.ref.ev[i].kind == REF_EV_CSM_PULSE && csm.ref.ev[i].a == 1)
                ledger_pulses++;
        CHECK("CSM_REPEAT_PULSES", csm.t,
              ledger_pulses >= 8 && csm.csm_gate_rises == ledger_pulses,
              "ledger pulses=%u chip slot2 gate rises=%u",
              ledger_pulses, csm.csm_gate_rises);
        /* every pulse must also produce a phase-generator reset on slot 2; a
         * dropped or doubled attack breaks this one-to-one correspondence */
        CHECK("CSM_PHASE_RESET_COUNT", csm.t,
              csm.pgrst2_rises == ledger_pulses,
              "slot2 phase resets=%u pulses=%u",
              csm.pgrst2_rises, ledger_pulses);
    }
    /* physical outputs: AC-coupled energy is nonzero on both channels. The raw
     * YM2612 idle level is a DC constant, which mean subtraction removes, so a
     * truly silent trace yields exactly zero. */
    run_advance(&csm, 24 * 240, 0);
    {
        unsigned dev = 0;
        long ac = audio_ac_energy(&csm, 0, csm.trace_len, &dev);
        CHECK("CSM_AUDIO_ENERGY", csm.t, ac > 0 && dev >= 50,
              "AC energy=%ld deviating samples=%u", ac, dev);
    }

    /* boundary 1: identical tone, one manual key-on, CSM disabled */
    memset(&s, 0, sizeof(s));
    t = emit_ch3_tone(&s, 0);
    t = emit_reg(&s, t, 0x28, 0xf2);
    run_init(&manual);
    run_script(&manual, &s, 1);
    /* the key-on is the final write; its data commits one clock later and the
     * slot-multiplexed pipeline takes up to a frame to reach each operator.
     * Advance two frames, then locate the gate and scan the attack window. */
    run_advance(&manual, manual.t + 24 * 2, 0);
    {
        const ref_event_t *mg = ref_first(&manual, REF_EV_GATE);
        CHECK("MANUAL_GATE_TIME", mg ? mg->t : -1, mg && mg->a == 2 && mg->b == 1,
              "manual slot2 gate t=%ld", mg ? mg->t : -1);
        if (mg) {
            unsigned saw_attack = 0, saw_level_zero = 0;
            long scan;
            /* scan back from the gate through six frames in a monotonic pass */
            for (scan = manual.t - 24 * 2; scan <= mg->t + 24 * 6; scan++) {
                if (scan < 0) continue;
                run_advance(&manual, scan, 0);
                if (probe_eg_state(&manual.chip, 2) == 0)
                    saw_attack = 1;
                if (probe_eg_level(&manual.chip, 2) == 0)
                    saw_level_zero = 1;
            }
            CHECK("MANUAL_ATTACK", mg->t,
                  saw_attack && saw_level_zero,
                  "attack state=%u zero level=%u", saw_attack, saw_level_zero);
        }
    }
    {
        unsigned csm_gates = 0, manual_gates = 0, i;
        for (i = 0; i < manual.ref.nev; i++) {
            if (manual.ref.ev[i].kind == REF_EV_CSM_GATE) csm_gates++;
            if (manual.ref.ev[i].kind == REF_EV_GATE
                && manual.ref.ev[i].b == 1) manual_gates++;
        }
        CHECK("MANUAL_NO_CSM_GATE", manual.t, csm_gates == 0,
              "CSM gate events under manual key=%u", csm_gates);
        /* exactly one manual gate per channel-3 operator, held (not pulsed) */
        CHECK("MANUAL_SINGLE_GATE", manual.t, manual_gates == 4,
              "manual gate events=%u", manual_gates);
    }
    /* now extend the same run to the full audio horizon */
    run_advance(&manual, 24 * 240, 0);
    {
        unsigned dev = 0;
        long ac = audio_ac_energy(&manual, 0, manual.trace_len, &dev);
        CHECK("MANUAL_AUDIO", manual.t, ac > 0 && dev >= 100,
              "manual AC energy=%ld dev=%u", ac, dev);
    }
    /* different gating sequences are not required to match sample-by-sample */
    CHECK("MANUAL_VS_CSM_DISTINCT", manual.t,
          manual.csm_gate_rises != csm.csm_gate_rises, "gate counts differ");

    /* boundary 2: timer runs but CSM is off -> channel 3 stays silent */
    memset(&s, 0, sizeof(s));
    t = emit_ch3_tone(&s, 0);
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x00);
    t = emit_reg(&s, t, 0x27, 0x05);
    run_init(&nocsm);
    run_script(&nocsm, &s, 1);
    run_advance(&nocsm, 24 * 240, 0);
    {
        unsigned dev = 0;
        long ac = audio_ac_energy(&nocsm, 0, nocsm.trace_len, &dev);
        CHECK("NOCSM_SILENT", nocsm.t, ac == 0 && dev == 0,
              "AC energy without key-on=%ld dev=%u", ac, dev);
    }
    CHECK("NOCSM_NO_GATE", nocsm.t, nocsm.csm_gate_rises == 0, "gates");
    /* the timer keeps free-running (recurring strobes) but never keys the tone */
    CHECK("NOCSM_TIMER_LIVE", nocsm.t, nocsm.a_strobe_events >= 8,
          "timer A overflow strobes=%u", nocsm.a_strobe_events);

    /* boundary 3: ch3 special frequency + manual key + CSM mode switch go
     * through the real pipeline together, not just one internal flag */
    memset(&s, 0, sizeof(s));
    t = emit_ch3_tone(&s, 0);
    /* block/fnum-high (0xac) must precede fnum-low (0xa8): the chip only
     * assembles block_3ch/fnum_3ch when 0xa8 is written, using the held 0xac */
    t = emit_reg_slow(&s, t, 0xac, 0x65);            /* block 4, fnum high 5 */
    t = emit_reg_slow(&s, t, 0xa8, 0xf0);            /* special ch3 fnum low */
    t = emit_reg(&s, t, 0x24, 0xff);
    t = emit_reg(&s, t, 0x25, 0x00);
    t = emit_reg(&s, t, 0x27, 0x85);                 /* CSM + special mode on */
    {
        long switch_at = t + 24 * 12;
        script_add(&s, switch_at, 0, 0x28);
        script_add(&s, switch_at + 2, 1, 0xf2);      /* manual key mid-stream */
        script_add(&s, switch_at + 4, 0, 0x27);
        script_add(&s, switch_at + 6, 1, 0x45);      /* CSM off, special stays */
    }
    {
        run_t sw;
        unsigned max_fnum_before = 0, max_fnum_after = 0;
        unsigned dev = 0;
        long ac;
        long i;
        run_init(&sw);
        run_script(&sw, &s, 1);
        /* right after setup the chip is in CSM + channel-3 special mode */
        run_advance(&sw, t + 24, 0);
        CHECK("SWITCH_CSM_MODE", sw.t,
              probe_mode_csm(&sw.chip) == 1 && probe_mode_ch3(&sw.chip) == 2,
              "mode_csm=%u mode_ch3=%u", probe_mode_csm(&sw.chip),
              probe_mode_ch3(&sw.chip));
        /* the special channel-3 frequency registers must actually be latched */
        CHECK("SWITCH_SPECIAL_LATCH", sw.t,
              sw.chip.fnum_3ch[0] == 1520 && sw.chip.block_3ch[0] == 4,
              "special fnum=%u block=%u", sw.chip.fnum_3ch[0],
              sw.chip.block_3ch[0]);
        /* the special fnum must reach the phase generator's fnum input over a
         * frame (the increment itself is pipelined and only live one cycle) */
        {
            long end = sw.t + 24;
            for (i = sw.t; i < end; i++) {
                run_advance(&sw, i, 0);
                if (sw.chip.pg_fnum > max_fnum_before)
                    max_fnum_before = sw.chip.pg_fnum;
            }
        }
        /* after the mid-stream switch: CSM clears but special mode (value 1)
         * and the manual key-on remain */
        run_advance(&sw, t + 24 * 16, 0);
        CHECK("SWITCH_RELEASED", sw.t,
              probe_mode_csm(&sw.chip) == 0 && probe_mode_ch3(&sw.chip) == 1
              && probe_gate(&sw.chip, 2) == 1,
              "after switch csm=%u ch3=%u gate=%u",
              probe_mode_csm(&sw.chip), probe_mode_ch3(&sw.chip),
              probe_gate(&sw.chip, 2));
        {
            long end = sw.t + 24;
            for (i = sw.t; i < end; i++) {
                run_advance(&sw, i, 0);
                if (sw.chip.pg_fnum > max_fnum_after)
                    max_fnum_after = sw.chip.pg_fnum;
            }
        }
        CHECK("SWITCH_SPECIAL_FREQ", sw.t,
              max_fnum_before == 1520 && max_fnum_after == 1520,
              "special pg_fnum %u/%u", max_fnum_before, max_fnum_after);
        run_advance(&sw, t + 24 * 60, 0);
        ac = audio_ac_energy(&sw, 0, sw.trace_len, &dev);
        CHECK("SWITCH_AUDIO", sw.t, ac > 0 && dev >= 50,
              "switch AC energy=%ld dev=%u", ac, dev);
    }
    return g_failures == 0;
}

typedef int (*test_fn)(void);
typedef struct { const char *name; test_fn fn; } test_entry_t;

int main(int argc, char **argv)
{
    static const test_entry_t tests[] = {
        { "timer_a_shortest",          test_timer_a_shortest },
        { "timer_a_longest",           test_timer_a_longest },
        { "rewrite_before_reload",     test_rewrite_before_reload },
        { "split_byte_update",         test_split_byte_update },
        { "load_enable_boundary",      test_load_enable_boundary },
        { "clear_adjacent_overflow",   test_clear_adjacent_overflow },
        { "timer_b_divider",           test_timer_b },
        { "read_no_side_effect",       test_read_has_no_side_effect },
        { "host_batching",             test_batching },
        { "csm_sound",                 test_csm_sound },
    };
    unsigned i;
    int run_one = -1;
    int rc = 0;
    if (argc > 1) {
        for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
            if (!strcmp(argv[1], tests[i].name)) run_one = (int)i;
        if (run_one < 0) {
            fprintf(stderr, "unknown test %s\n", argv[1]);
            return 2;
        }
    }
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int before;
        int ok;
        if (run_one >= 0 && (int)i != run_one) continue;
        g_failures = 0;
        g_checks = 0;
        g_fail_tag[0] = 0;
        g_fail_detail[0] = 0;
        before = g_failures;
        ok = tests[i].fn();
        if (ok) {
            printf("PASS %-28s checks=%d\n", tests[i].name, g_checks);
        } else {
            rc = 1;
            printf("FAIL %-28s checks=%d first_deviation tag=%s t=%ld detail=%s\n",
                   tests[i].name, g_checks, g_fail_tag, g_fail_t, g_fail_detail);
            if (g_active_script) dump_replay(g_active_script);
        }
        (void)before;
    }
    if (rc == 0)
        printf("ALL_TIMING_TESTS_PASSED\n");
    return rc;
}
