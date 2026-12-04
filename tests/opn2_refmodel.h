/*
 * opn2_refmodel.h - independent timer/CSM timing reference and event ledger.
 *
 * This reference is written from the YM2612/YM3438 datasheet behaviour and the
 * chip's clocking convention (24 internal cycles make one frame; one
 * OPN2_Clock() call advances one internal cycle). It shares no code with
 * ym3438.c: the counter, load-edge, divider and CSM equations below are an
 * independent, datasheet-style re-derivation, used only to generate expected
 * event times. The device under test is always driven through its real public
 * entry points; this model is fed the same abstract register-write stream and
 * independently reconstructs the write-bus commit delay so every predicted
 * event can be correlated with the write or overflow that causes it.
 */
#ifndef OPN2_REFMODEL_H
#define OPN2_REFMODEL_H

#include <stddef.h>
#include <string.h>

#define REF_FRAME_CYCLES   24u
#define REF_A_PERIOD_BITS  10u
#define REF_B_PERIOD_BITS  8u
#define REF_B_SUBDIV       16u
#define REF_MAX_EVENTS     16384u
#define REF_MAX_SCRIPT     1024u
#define REF_MAX_PENDING    8u
#define REF_SLOTS          24u
#define REF_CH3_SLOTS      4u

enum {
    REF_EV_COMMIT = 1,      /* a: port, b: value                                   */
    REF_EV_BUSY_RISE,
    REF_EV_BUSY_FALL,
    REF_EV_A_LOAD_EDGE,     /* load button 0->1 recognised at frame phase 2        */
    REF_EV_A_RELOAD,        /* a: counter value loaded                             */
    REF_EV_A_OVERFLOW,      /* transient overflow strobe                           */
    REF_EV_A_FLAG,          /* latched status bit 0 / IRQ source                   */
    REF_EV_A_FLAG_CLEAR,
    REF_EV_B_LOAD_EDGE,
    REF_EV_B_RELOAD,
    REF_EV_B_OVERFLOW,
    REF_EV_B_FLAG,          /* latched status bit 1 / IRQ source                   */
    REF_EV_B_FLAG_CLEAR,
    REF_EV_IRQ_RISE,        /* combined IRQ pin                                     */
    REF_EV_IRQ_FALL,
    REF_EV_CSM_PULSE,       /* a: mode_kon_csm level                               */
    REF_EV_CSM_GATE,        /* a: slot, b: new gate level (channel 3 operators)    */
    REF_EV_GATE,            /* a: slot, b: new gate level (manual key-on)          */
    REF_EV_PG_RESET         /* a: slot, phase generator reset reaches the slot     */
};

typedef struct {
    long          t;
    unsigned      kind;
    unsigned      a;
    unsigned      b;
    unsigned      write_id;   /* causing write (0 = caused by an overflow) */
    const char   *what;
} ref_event_t;

typedef struct {
    long      t;
    unsigned  port;
    unsigned  value;
    unsigned  id;
} ref_write_t;

typedef struct {
    long      t;
    unsigned  port;
    unsigned  value;
    unsigned  id;
} ref_pending_t;

typedef struct {
    long      t;

    /* write bus / busy reconstruction */
    unsigned  busy;
    unsigned  wb;               /* internal write_busy flip-flop */
    unsigned  wbcnt;
    unsigned  address;

    /* register image, built only from committed bus writes */
    unsigned  r24, r25, r26;
    unsigned  a_load, a_enable, a_reset;
    unsigned  b_load, b_enable, b_reset;
    unsigned  csm;

    /* Timer A state */
    unsigned  ra;
    unsigned  a_cnt, a_ov, a_flag, a_load_lock, a_load_latch;
    /* Timer B state */
    unsigned  rb;
    unsigned  b_cnt, b_sub, b_ov, b_flag, b_load_lock, b_load_latch;

    /* CSM / manual key-on state */
    unsigned  koncsm;
    unsigned  mode_kon[REF_SLOTS];
    unsigned  gate[REF_SLOTS];
    unsigned  gate_csm[REF_SLOTS]; /* 1 while a held gate was opened by CSM */
    unsigned  kon_channel;
    unsigned  kon_op[4];

    /* scheduled future events (phase reset is delayed two cycles) */
    ref_event_t sched[REF_MAX_PENDING * 2];
    unsigned    nsched;

    ref_event_t  ev[REF_MAX_EVENTS];
    unsigned     nev;
    ref_write_t  script[REF_MAX_SCRIPT];
    unsigned     nwr;
    ref_pending_t pending[REF_MAX_PENDING];
    unsigned     npending;
} ref_model_t;

static void ref_emit(ref_model_t *m, unsigned kind, unsigned a, unsigned b,
                     unsigned write_id, const char *what)
{
    if (m->nev >= REF_MAX_EVENTS) return;
    m->ev[m->nev].t = m->t;
    m->ev[m->nev].kind = kind;
    m->ev[m->nev].a = a;
    m->ev[m->nev].b = b;
    m->ev[m->nev].write_id = write_id;
    m->ev[m->nev].what = what;
    m->nev++;
}

static void ref_schedule(ref_model_t *m, long when, unsigned kind, unsigned a,
                         unsigned b, const char *what)
{
    unsigned i;
    for (i = 0; i < m->nsched; i++) {
        if (m->sched[i].t == 0) break;
    }
    if (i >= REF_MAX_PENDING * 2) return;
    m->sched[i].t = when;
    m->sched[i].kind = kind;
    m->sched[i].a = a;
    m->sched[i].b = b;
    m->sched[i].write_id = 0;
    m->sched[i].what = what;
    m->nsched++;
}

static void ref_flush_scheduled(ref_model_t *m)
{
    unsigned i;
    for (i = 0; i < m->nsched; ) {
        if (m->sched[i].t == m->t) {
            ref_emit(m, m->sched[i].kind, m->sched[i].a, m->sched[i].b, 0,
                     m->sched[i].what);
            m->sched[i] = m->sched[m->nsched - 1];
            m->nsched--;
        } else {
            i++;
        }
    }
}

static void ref_init(ref_model_t *m)
{
    memset(m, 0, sizeof(*m));
    m->kon_channel = 0xffu;
}

/* Register the same abstract bus write the host issues. The write-bus shift
 * register commits it one internal cycle later, independently modelled here. */
static void ref_write(ref_model_t *m, long issue_t, unsigned port, unsigned value)
{
    if (m->nwr < REF_MAX_SCRIPT) {
        m->script[m->nwr].t = issue_t;
        m->script[m->nwr].port = port;
        m->script[m->nwr].value = value;
        m->script[m->nwr].id = m->nwr + 1;
    }
    if (m->npending < REF_MAX_PENDING) {
        m->pending[m->npending].t = issue_t + 1;
        m->pending[m->npending].port = port & 3;
        m->pending[m->npending].value = value;
        m->pending[m->npending].id = m->nwr;
        m->npending++;
    }
}

static unsigned ref_irq(const ref_model_t *m)
{
    return m->a_flag | m->b_flag;
}

/* Timer A: 10-bit up counter. It counts only while the load button is held,
 * reloads from the period register on a load edge or on its own overflow, and
 * the overflow strobe of one frame becomes a latched flag one frame later when
 * IRQ enable is set. */
static void ref_step_timer_a(ref_model_t *m, unsigned cy)
{
    unsigned load = m->a_ov;
    unsigned time;
    unsigned reloaded;
    unsigned new_ov;
    unsigned new_flag;

    if (cy == 2) {
        unsigned edge = (!m->a_load_lock && m->a_load);
        m->a_load_lock = m->a_load;
        load |= edge;
        if (edge)
            ref_emit(m, REF_EV_A_LOAD_EDGE, 0, 0, m->nwr, "0x27 load edge");
        /* CSM key-on pulse follows the same load/overflow strobe. */
        {
            unsigned pulse = m->csm ? load : 0;
            if (pulse != m->koncsm)
                ref_emit(m, REF_EV_CSM_PULSE, pulse, 0, 0, "csm key-on strobe");
            m->koncsm = pulse;
        }
    }

    time = m->a_load_latch ? m->ra : m->a_cnt;
    reloaded = m->a_load_latch;
    m->a_load_latch = load;

    if (cy == 1 && m->a_load_lock)
        time++;

    if (m->a_reset) {
        m->a_reset = 0;
        if (m->a_flag)
            ref_emit(m, REF_EV_A_FLAG_CLEAR, 0, 0, m->nwr, "0x27 flag reset");
        m->a_flag = 0;
    } else {
        new_flag = m->a_flag | (m->a_ov & m->a_enable);
        if (new_flag && !m->a_flag)
            ref_emit(m, REF_EV_A_FLAG, 0, 0, 0, "timerA overflow latched");
        m->a_flag = new_flag;
    }

    new_ov = (time >> REF_A_PERIOD_BITS) & 1u;
    if (new_ov && !m->a_ov)
        ref_emit(m, REF_EV_A_OVERFLOW, time, 0, 0, "timerA counter overflow");
    m->a_ov = new_ov;
    m->a_cnt = time & ((1u << REF_A_PERIOD_BITS) - 1u);
    if (reloaded)
        ref_emit(m, REF_EV_A_RELOAD, m->a_cnt, 0, 0, "timerA period reload");
}

/* Timer B: 8-bit up counter clocked from a free-running 16-way sub-divider. */
static void ref_step_timer_b(ref_model_t *m, unsigned cy)
{
    unsigned load = m->b_ov;
    unsigned time;
    unsigned reloaded;
    unsigned new_ov;
    unsigned new_flag;

    if (cy == 2) {
        unsigned edge = (!m->b_load_lock && m->b_load);
        m->b_load_lock = m->b_load;
        load |= edge;
        if (edge)
            ref_emit(m, REF_EV_B_LOAD_EDGE, 0, 0, m->nwr, "0x27 load edge");
    }

    time = m->b_load_latch ? m->rb : m->b_cnt;
    reloaded = m->b_load_latch;
    m->b_load_latch = load;

    /* Sub-divider and its carry both act on phase 1: the divider reaches 16,
     * clocks the 8-bit counter in the same cycle, and is then masked to 0.
     * The carry is gated by the load button locked on the previous frame. */
    if (cy == 1) {
        m->b_sub = (m->b_sub + 1u) & (REF_B_SUBDIV - 1u);
        if (m->b_sub == 0 && m->b_load_lock)
            time++;
    }

    if (m->b_reset) {
        m->b_reset = 0;
        if (m->b_flag)
            ref_emit(m, REF_EV_B_FLAG_CLEAR, 0, 0, m->nwr, "0x27 flag reset");
        m->b_flag = 0;
    } else {
        new_flag = m->b_flag | (m->b_ov & m->b_enable);
        if (new_flag && !m->b_flag)
            ref_emit(m, REF_EV_B_FLAG, 0, 0, 0, "timerB overflow latched");
        m->b_flag = new_flag;
    }

    new_ov = (time >> REF_B_PERIOD_BITS) & 1u;
    if (new_ov && !m->b_ov)
        ref_emit(m, REF_EV_B_OVERFLOW, time, 0, 0, "timerB counter overflow");
    m->b_ov = new_ov;
    m->b_cnt = time & ((1u << REF_B_PERIOD_BITS) - 1u);
    if (reloaded)
        ref_emit(m, REF_EV_B_RELOAD, m->b_cnt, 0, 0, "timerB period reload");
}

/* Channel 3 operator slots, in the order the 24-slot pipeline visits them. */
static const unsigned ref_ch3_slots[REF_CH3_SLOTS] = { 2, 8, 14, 20 };

static void ref_step_keyon(ref_model_t *m, unsigned slot)
{
    unsigned chan = slot % 6;
    unsigned new_gate;

    /* manual key-on register distributes to the channel's four operators */
    if (slot == m->kon_channel) {
        m->mode_kon[chan]        = m->kon_op[0];
        m->mode_kon[chan + 12]   = m->kon_op[1];
        m->mode_kon[chan + 6]    = m->kon_op[2];
        m->mode_kon[chan + 18]   = m->kon_op[3];
    }

    new_gate = m->mode_kon[slot];
    if (chan == 2 && m->koncsm)
        new_gate = 1;  /* CSM overrides channel 3 for one frame */

    if (new_gate != m->gate[slot]) {
        unsigned is_csm = (chan == 2)
            && (m->koncsm || m->gate_csm[slot]);
        if (is_csm)
            ref_emit(m, REF_EV_CSM_GATE, slot, new_gate, 0, "csm operator gate");
        else
            ref_emit(m, REF_EV_GATE, slot, new_gate, m->nwr, "manual key gate");
        /* remember the source so the falling edge of a one-frame CSM pulse is
         * still attributed to CSM after the strobe has already cleared */
        if (chan == 2 && m->koncsm && new_gate)
            m->gate_csm[slot] = 1;
        if (!new_gate)
            m->gate_csm[slot] = 0;
        /* the envelope block recognises the rising edge and requests a phase
         * reset two internal cycles later at the same slot */
        if (new_gate && !m->gate[slot])
            ref_schedule(m, m->t + 2, REF_EV_PG_RESET, slot, 0,
                         "phase reset after key-on");
        m->gate[slot] = new_gate;
    }
}

static void ref_apply_commit(ref_model_t *m, unsigned port, unsigned value)
{
    if ((port & 1) == 0) {
        m->address = value;
        return;
    }
    switch (m->address) {
    case 0x24:
        m->r24 = value;
        m->ra = ((m->r24 << 2) & 0x3ffu) | (m->r25 & 0x03u);
        break;
    case 0x25:
        m->r25 = value;
        m->ra = ((m->r24 << 2) & 0x3ffu) | (m->r25 & 0x03u);
        break;
    case 0x26:
        m->r26 = value & 0xffu;
        m->rb = m->r26;
        break;
    case 0x27:
        m->csm      = ((value >> 6) & 0x03u) == 2;
        m->a_load   = value & 0x01u;
        m->b_load   = (value >> 1) & 0x01u;
        m->a_enable = (value >> 2) & 0x01u;
        m->b_enable = (value >> 3) & 0x01u;
        m->a_reset  = (value >> 4) & 0x01u;
        m->b_reset  = (value >> 5) & 0x01u;
        break;
    case 0x28:
        m->kon_op[0] = (value >> 4) & 1u;
        m->kon_op[1] = (value >> 5) & 1u;
        m->kon_op[2] = (value >> 6) & 1u;
        m->kon_op[3] = (value >> 7) & 1u;
        if ((value & 0x03u) == 0x03u)
            m->kon_channel = 0xffu;
        else
            m->kon_channel = (value & 0x03u) + (((value >> 2) & 1u) * 3u);
        break;
    default:
        break;
    }
}

/* Advance one internal cycle. Returns the number of events newly logged. */
static unsigned ref_step(ref_model_t *m)
{
    unsigned cy;
    unsigned before = m->nev;
    unsigned irq_before;
    unsigned en_d = 0;
    unsigned old_wb;
    unsigned new_wbcnt;
    unsigned i;
    /* bus writes enabled this cycle are applied to the register image only at
     * the end of the cycle, matching DoRegWrite running after the timers. */
    struct { unsigned port; unsigned value; } commits[REF_MAX_PENDING];
    unsigned ncommits = 0;

    m->t++;
    cy = (unsigned)((m->t - 1) % REF_FRAME_CYCLES);

    /* 1. write-bus IO: writes issued one cycle ago enable the bus now. */
    for (i = 0; i < m->npending; ) {
        if (m->pending[i].t == m->t) {
            if (m->pending[i].port & 1)
                en_d = 1;
            ref_emit(m, REF_EV_COMMIT, m->pending[i].port,
                     m->pending[i].value, m->pending[i].id, "bus commit");
            commits[ncommits].port = m->pending[i].port;
            commits[ncommits].value = m->pending[i].value;
            ncommits++;
            m->pending[i] = m->pending[m->npending - 1];
            m->npending--;
        } else {
            i++;
        }
    }
    old_wb = m->wb;
    m->busy = old_wb;
    /* mirror the hardware: the carry is tested before the 5-bit mask */
    new_wbcnt = m->wbcnt + old_wb;
    m->wb = (old_wb && !((new_wbcnt >> 5) & 1u)) || en_d;
    m->wbcnt = new_wbcnt & 0x1fu;
    if (m->busy && !old_wb)
        ref_emit(m, REF_EV_BUSY_RISE, 0, 0, 0, "write busy");
    if (!m->busy && old_wb)
        ref_emit(m, REF_EV_BUSY_FALL, 0, 0, 0, "write busy done");

    /* 2. timers, 3. key-on, exactly as the pipeline orders them. */
    irq_before = ref_irq(m);
    ref_step_timer_a(m, cy);
    ref_step_timer_b(m, cy);
    if (ref_irq(m) != irq_before)
        ref_emit(m, ref_irq(m) ? REF_EV_IRQ_RISE : REF_EV_IRQ_FALL,
                 0, 0, 0, "IRQ pin");

    ref_step_keyon(m, cy);

    /* 4. register writes land after the timer/key-on stage of the same cycle. */
    for (i = 0; i < ncommits; i++)
        ref_apply_commit(m, commits[i].port, commits[i].value);

    ref_flush_scheduled(m);
    return m->nev - before;
}

#endif /* OPN2_REFMODEL_H */
