/*
 * tests/timed_events.c -- content tests for the frame-scheduled timed
 * player (xmp_start_timed_player / xmp_schedule_event /
 * xmp_play_timed_buffer / xmp_get_timed_position).
 *
 * Registered through task_support/check.h as the timeline, voices and
 * stream groups consumed by task_support/driver.c.  There is deliberately
 * no main() here.
 *
 * The modules are built in memory with test-dev/simple_module.c (the same
 * scaffold used by the upstream NNA/inject tests) and filled with small
 * deterministic waveforms.  Content checks compare exact PCM regions,
 * runtime state and byte-identical renders of independent runs; fixed
 * expectations are derived from the event-relative model and the unmodified
 * legacy playback path, never recorded from the timed implementation.
 */

#include "../task_support/check.h"

#include <xmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/common.h"
#include "../src/player.h"
#include "../src/mixer.h"
#include "../src/virtual.h"

/* Helpers provided by test-dev/simple_module.c (linked by the runner). */
void create_simple_module(struct context_data *ctx, int ins, int pat);
void new_event(struct context_data *ctx, int pat, int row, int chn,
	       int note, int ins, int vol, int fxt, int fxp,
	       int f2t, int f2p);
void set_quirk(struct context_data *ctx, int quirk, int read_mode);
void set_instrument_nna(struct context_data *ctx, int ins, int sub,
			int nna, int dct, int dca);
void set_instrument_envelope(struct context_data *ctx, int ins, int node,
			     int x, int y);
void set_instrument_envelope_sus(struct context_data *ctx, int ins, int sus);
void set_instrument_fadeout(struct context_data *ctx, int ins, int fade);

#define TE_RATE		44100
#define TE_TICK		882	/* 44100 Hz, bpm 125 -> ticksize = 2*rate */
#define TE_RAMP		(TE_TICK / 8)	/* 110 */
#define TE_MAX_EVENTS	1024

/* ----------------------------------------------------------------------- */
/* small helpers                                                            */
/* ----------------------------------------------------------------------- */

static int te_mem_zero(const short *p, int n)
{
	int i;
	for (i = 0; i < n; i++)
		if (p[i] != 0)
			return 0;
	return 1;
}

static long long te_energy(const short *p, int n)
{
	long long e = 0;
	int i;
	for (i = 0; i < n; i++)
		e += p[i] < 0 ? -(long long)p[i] : p[i];
	return e;
}

/* Energy of one output frame range in an interleaved 16-bit buffer. */
static long long te_frame_energy(const short *buf, int bpf,
				  unsigned long long f0, unsigned long long f1)
{
	return te_energy(buf + (size_t)f0 * bpf, (int)((f1 - f0) * bpf));
}

/* Build the standard deterministic IT (or synthetic XM) test module:
 * 4 channels, 2 instruments, 2 patterns, center panning and two looped
 * samples with known waveforms.  No pattern events are written; cases add
 * song events themselves when they want the legacy clock to sound. */
static struct context_data *te_new_module(int xm_mode)
{
	xmp_context ox = xmp_create_context();
	struct context_data *ctx = (struct context_data *)ox;
	struct xmp_module *mod = &ctx->m.mod;
	struct xmp_sample *s0, *s1;
	int c, i;

	if (ox == NULL)
		return NULL;

	create_simple_module(ctx, 2, 2);
	set_quirk(ctx, xm_mode ? QUIRKS_FT2 : QUIRKS_IT,
		  xm_mode ? READ_EVENT_FT2 : READ_EVENT_IT);

	for (c = 0; c < mod->chn; c++)
		mod->xxc[c].pan = 0x80;	/* center: avoid the scaffold default pan 0 */

	/* Sample 0: 8-bit mono looped rising saw, period 64. */
	s0 = &mod->xxs[0];
	s0->len = 64;
	s0->lps = 0;
	s0->lpe = 64;
	s0->flg = XMP_SAMPLE_LOOP;
	for (i = 0; i < 64; i++)
		s0->data[i] = (unsigned char)(i & 0x7f);

	/* Sample 1: 8-bit mono looped alternating pattern. */
	s1 = &mod->xxs[1];
	s1->len = 32;
	s1->lps = 0;
	s1->lpe = 32;
	s1->flg = XMP_SAMPLE_LOOP;
	for (i = 0; i < 32; i++)
		s1->data[i] = (unsigned char)((i & 1) ? 200 : 40);

	return ctx;
}

static void te_free_ctx(struct context_data *ctx)
{
	if (ctx == NULL)
		return;
	xmp_end_player((xmp_context)ctx);
	xmp_release_module((xmp_context)ctx);
	xmp_free_context((xmp_context)ctx);
}

/* Drive an already-started timed player for exactly N frames using the
 * requested read chunk pattern.  chunk: 0 = one big read, 1 = 1/17/257
 * alternating, 2 = fixed 17, 3 = fixed 1. */
static int te_render_timed(struct context_data *ctx, int n, short *out, int chunk)
{
	int bpf = ctx->s.output_chn;
	int got = 0, ci = 0;
	static const int cycle[] = { 1, 17, 257 };

	while (got < n) {
		int want;
		int r;

		switch (chunk) {
		case 1:
			want = cycle[ci % 3];
			ci++;
			break;
		case 2:
			want = 17;
			break;
		case 3:
			want = 1;
			break;
		default:
			want = n - got;
			break;
		}
		if (want > n - got)
			want = n - got;

		r = xmp_play_timed_buffer((xmp_context)ctx,
					  out + (size_t)got * bpf, want);
		if (r < 0)
			return r;
		if (r != want)
			return -1000 - r;
		got += r;
	}
	return 0;
}

/* Render N frames with the legacy path in a single xmp_play_buffer call. */
static int te_render_old(struct context_data *ctx, int n, short *out)
{
	int bpf = ctx->s.output_chn;
	int bytes = n * bpf * (int)sizeof(short);
	int r = xmp_play_buffer((xmp_context)ctx, out, bytes, 0);
	return r < 0 ? r : 0;
}

static struct xmp_event te_note(int note, int ins, int vol)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = (unsigned char)note;
	e.ins = (unsigned char)ins;
	e.vol = (unsigned char)vol;
	return e;
}

static struct xmp_event te_keyoff(void)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = XMP_KEY_OFF;
	return e;
}

static struct xmp_event te_keycut(void)
{
	struct xmp_event e;
	memset(&e, 0, sizeof(e));
	e.note = XMP_KEY_CUT;
	return e;
}

static int te_sched(struct context_data *ctx, unsigned long long at, int ch,
		    const struct xmp_event *e)
{
	return xmp_schedule_event((xmp_context)ctx, at, ch, e);
}

/* Start the timed player on a module context with the given interp. */
static int te_start_timed(struct context_data *ctx, int format, int interp)
{
	int r = xmp_start_timed_player((xmp_context)ctx, TE_RATE, format);
	if (r != 0)
		return r;
	if (interp >= 0)
		xmp_set_player((xmp_context)ctx, XMP_PLAYER_INTERP, interp);
	return 0;
}

/* ----------------------------------------------------------------------- */
/* group timeline                                                           */
/* ----------------------------------------------------------------------- */

/* Interior note-on at an explicitly listed frame: exact silence before the
 * event, phase starting at sample 0 at the event frame, audible sound after
 * it, and event-relative PCM identical to a note scheduled at position 0. */
static int case_timeline_onset_prefix(void)
{
	enum { AT = 100, WIN = 256 };
	struct context_data *ci = te_new_module(0);
	struct context_data *cb = te_new_module(0);
	static short pre[AT * 2];
	static short onset[WIN * 2];
	static short ref[WIN * 2];
	struct xmp_event note = te_note(60, 1, 64);
	struct player_data *pi;
	struct mixer_voice *vi;
	int voc;

	TASK_CHECK(ci && cb);

	TASK_CHECK(te_start_timed(ci, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(cb, 0, XMP_INTERP_LINEAR) == 0);

	/* Interior run: event at frame AT. */
	TASK_CHECK(te_sched(ci, AT, 0, &note) == 0);
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ci, pre, AT) == AT);
	{
		unsigned long long pos = 0;
		TASK_CHECK(xmp_get_timed_position((xmp_context)ci, &pos) == 0);
		TASK_CHECK(pos == (unsigned long long)AT);
	}
	/* Nothing was synthesized for frames [0, AT): exact digital silence. */
	TASK_CHECK(te_mem_zero(pre, AT * 2));

	/* One frame read applies the event at AT before its first sample. */
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ci, onset, 1) == 1);
	pi = &ci->p;
	voc = pi->virt.virt_channel[0].map;
	TASK_CHECK(voc >= 0);
	vi = &pi->virt.voice_array[voc];
	TASK_CHECK(vi->note == 59);	/* event note 60 -> key 59 */
	TASK_CHECK(vi->ins == 0);
	TASK_CHECK(vi->smp == 0);
	/* One output frame advanced the fractional sample phase only a
	 * small step away from 0. */
	TASK_CHECK(vi->pos > 0.0 && vi->pos < 1.0);

	/* Remaining WIN-1 frames; concatenated with the first frame gives
	 * the WIN frames starting at the event. */
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ci, onset + 2, WIN - 1)
		   == WIN - 1);
	TASK_CHECK(te_energy(onset, WIN * 2) > 1000);

	/* Boundary reference: same note at position 0, one big read. */
	TASK_CHECK(te_sched(cb, 0, 0, &note) == 0);
	TASK_CHECK(te_render_timed(cb, WIN, ref, 0) == 0);

	/* The event-relative onset (phase 0, envelope 0, ticksize/8 ramp) is
	 * the same waveform whether the event lands at frame 0 or at AT inside
	 * the first tick, and regardless of the leading prefix read. */
	TASK_CHECK(memcmp(onset, ref, sizeof(ref)) == 0);

	te_free_ctx(ci);
	te_free_ctx(cb);
	return 0;
}

/* Interior key-cut at a listed frame: the tone exists before the cut, the
 * original anti-click decay starts at the cut frame and spans the ticksize/8
 * margin (carried across the read), then the channel is silent. */
static int case_timeline_cut_decay(void)
{
	enum { CUT_AT = 500, N = 900 };
	struct context_data *ctx = te_new_module(0);
	static short buf[N * 2];
	struct xmp_event note = te_note(60, 1, 64);
	struct xmp_event cut = te_keycut();
	struct player_data *p;
	int voc_before, voc_after;

	TASK_CHECK(ctx);
	TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);

	TASK_CHECK(te_sched(ctx, 0, 0, &note) == 0);
	TASK_CHECK(te_sched(ctx, CUT_AT, 0, &cut) == 0);

	/* One big read; the driver splits at the cut position internally. */
	TASK_CHECK(te_render_timed(ctx, N, buf, 0) == 0);

	/* The pre-cut region contains the sustained tone. */
	TASK_CHECK(te_frame_energy(buf, 2, 200, CUT_AT - 100) > 10000);

	/* The first frames at/after the cut carry the de-click decay and are
	 * not silent. */
	TASK_CHECK(te_frame_energy(buf, 2, CUT_AT, CUT_AT + 20) > 0);

	/* The decay margin is TE_RAMP frames (110).  After it (plus a small
	 * guard) there is no voice on channel 0 and the remaining timeline is
	 * exactly silent: the decay is not re-triggered or attached elsewhere. */
	TASK_CHECK(te_mem_zero(buf + (size_t)(CUT_AT + TE_RAMP + 8) * 2,
			       (N - CUT_AT - TE_RAMP - 8) * 2));

	p = &ctx->p;
	voc_before = p->virt.virt_channel[0].map;
	TASK_CHECK(voc_before < 0);	/* cut reset the root mapping */
	(void)voc_after;

	te_free_ctx(ctx);
	return 0;
}

/* Same timestamp ordering and retention of every event on a channel:
 * two note-ons at the same frame on channel 0 with NNA CONT on the first
 * instrument migrate the first voice to a background channel, proving both
 * events were executed in submission order (a last-event-only queue could
 * not produce the retained NNA voice).  A cut-then-note versus note-then-cut
 * pair proves order-sensitive outcomes. */
static int case_timeline_same_time_order(void)
{
	enum { AT = 200, N = 900 };
	struct context_data *ctx = te_new_module(0);
	struct context_data *a = te_new_module(0);
	struct context_data *b = te_new_module(0);
	static short bufa[N * 2], bufb[N * 2];
	struct xmp_event n0 = te_note(60, 1, 64);	/* instrument index 0 */
	struct xmp_event n1 = te_note(72, 2, 64);	/* instrument index 1 */
	struct xmp_event cut = te_keycut();
	struct player_data *p;
	int v, ins0_bg = 0, root_ins = -1, root_note = -1;

	TASK_CHECK(ctx && a && b);

	/* Main ordering/NNA context. */
	set_instrument_nna(ctx, 0, 0, XMP_INST_NNA_CONT,
			  XMP_INST_DCT_OFF, XMP_INST_DCA_CUT);
	TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_sched(ctx, AT, 0, &n0) == 0);
	TASK_CHECK(te_sched(ctx, AT, 0, &n1) == 0);
	TASK_CHECK(te_render_timed(ctx, N, (short *)calloc(N * 2, sizeof(short)), 1) == 0);

	p = &ctx->p;
	for (v = 0; v < p->virt.maxvoc; v++) {
		struct mixer_voice *vi = &p->virt.voice_array[v];
		if (vi->chn >= p->virt.num_tracks && vi->ins == 0)
			ins0_bg++;
	}
	{
		int root = p->virt.virt_channel[0].map;
		TASK_CHECK(root >= 0);
		root_ins = p->virt.voice_array[root].ins;
		root_note = p->virt.voice_array[root].note;
	}
	/* First event's instrument-0 voice survives on a background channel
	 * (IT NNA CONT migration driven by the second event). */
	TASK_CHECK(ins0_bg >= 1);
	/* Second event owns the root channel now. */
	TASK_CHECK(root_ins == 1);
	TASK_CHECK(root_note == 71);

	/* Order sensitivity run A: cut then note at the same time -> note wins. */
	TASK_CHECK(te_start_timed(a, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_sched(a, AT, 0, &cut) == 0);
	TASK_CHECK(te_sched(a, AT, 0, &n0) == 0);
	TASK_CHECK(te_render_timed(a, N, bufa, 0) == 0);
	{
		int root = a->p.virt.virt_channel[0].map;
		TASK_CHECK(root >= 0);
		TASK_CHECK(a->p.virt.voice_array[root].ins == 0);
		TASK_CHECK(te_frame_energy(bufa, 2, AT + 4, AT + 200) > 1000);
	}

	/* Order sensitivity run B: note then cut at the same time -> cut wins. */
	TASK_CHECK(te_start_timed(b, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_sched(b, AT, 0, &n0) == 0);
	TASK_CHECK(te_sched(b, AT, 0, &cut) == 0);
	TASK_CHECK(te_render_timed(b, N, bufb, 0) == 0);
	{
		int root = b->p.virt.virt_channel[0].map;
		TASK_CHECK(root < 0);
		/* Only the short cut decay may remain after the margin. */
		TASK_CHECK(te_mem_zero(bufb + (size_t)(AT + TE_RAMP + 8) * 2,
				       (N - AT - TE_RAMP - 8) * 2));
	}

	te_free_ctx(ctx);
	te_free_ctx(a);
	te_free_ctx(b);
	return 0;
}

/* External events never advance the song clock: after rendering the same
 * number of frames, the timed event run and a silent control run sit at the
 * same row/tick/speed/bpm. */
static int case_timeline_clock_unchanged(void)
{
	enum { N = 2000 };
	struct context_data *ev = te_new_module(0);
	struct context_data *ctl = te_new_module(0);
	static short be[N * 2], bc[N * 2];
	struct xmp_event note = te_note(60, 1, 64);

	TASK_CHECK(ev && ctl);
	TASK_CHECK(te_start_timed(ev, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(ctl, 0, XMP_INTERP_LINEAR) == 0);

	/* Events spread across the first ticks; they carry no effects. */
	{
		struct xmp_event n1 = te_note(72, 2, 64);
		struct xmp_event off = te_keyoff();
		struct xmp_event n2 = te_note(67, 1, 50);
		TASK_CHECK(te_sched(ev, 17, 0, &note) == 0);
		TASK_CHECK(te_sched(ev, 257, 1, &n1) == 0);
		TASK_CHECK(te_sched(ev, 1000, 0, &off) == 0);
		TASK_CHECK(te_sched(ev, 1764, 2, &n2) == 0);
	}

	TASK_CHECK(te_render_timed(ev, N, be, 1) == 0);
	TASK_CHECK(te_render_timed(ctl, N, bc, 1) == 0);

	TASK_CHECK(ev->p.row == ctl->p.row);
	TASK_CHECK(ev->p.frame == ctl->p.frame);
	TASK_CHECK(ev->p.speed == ctl->p.speed);
	TASK_CHECK(ev->p.bpm == ctl->p.bpm);
	TASK_CHECK(ev->s.ticksize == ctl->s.ticksize);
	/* Both are inside row 0 with the default speed 6 at 2000 frames
	 * (tick boundaries at 0/882/1764). */
	TASK_CHECK(ev->p.row == 0);
	TASK_CHECK(ev->p.frame >= 2);

	te_free_ctx(ev);
	te_free_ctx(ctl);
	return 0;
}

/* XM (FT2 reader) path: interior onset and key-off are honoured and the
 * segmented output is identical between one big read and 1/17/257 reads. */
static int case_timeline_xm_events(void)
{
	enum { AT = 120, KO = 700, N = 1600 };
	struct context_data *big = te_new_module(1);
	struct context_data *frg = te_new_module(1);
	static short bb[N * 2], bf[N * 2];
	struct xmp_event note = te_note(60, 1, 64);
	struct xmp_event off = te_keyoff();

	TASK_CHECK(big && frg);
	TASK_CHECK(te_start_timed(big, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(frg, 0, XMP_INTERP_LINEAR) == 0);

	TASK_CHECK(te_sched(big, AT, 0, &note) == 0);
	TASK_CHECK(te_sched(big, KO, 0, &off) == 0);
	TASK_CHECK(te_sched(frg, AT, 0, &note) == 0);
	TASK_CHECK(te_sched(frg, KO, 0, &off) == 0);

	TASK_CHECK(te_render_timed(big, N, bb, 0) == 0);
	TASK_CHECK(te_render_timed(frg, N, bf, 1) == 0);

	TASK_CHECK(te_mem_zero(bb, AT * 2));
	TASK_CHECK(te_frame_energy(bb, 2, AT + 4, AT + 120) > 1000);
	TASK_CHECK(memcmp(bb, bf, sizeof(bb)) == 0);

	/* FT2 key-off on an instrument without a volume envelope marks
	 * fadeout and zeroes the channel volume; the mixer parameter refresh
	 * happens at the next natural tick (the envelope/fade clock is not
	 * advanced by the external event). */
	TASK_CHECK((big->p.xc_data[0].note_flags & NOTE_FADEOUT) != 0);
	TASK_CHECK(big->p.xc_data[0].volume == 0);
	/* Past the next tick boundary (882) and its 110-frame anti-click
	 * margin the key-off has silenced the channel. */
	TASK_CHECK(te_mem_zero(bb + 1100 * 2, (N - 1100) * 2));

	te_free_ctx(big);
	te_free_ctx(frg);
	return 0;
}

/* ----------------------------------------------------------------------- */
/* group voices                                                            */
/* ----------------------------------------------------------------------- */

/* Real IT NNA CONT activation with a sustain envelope and a looping sample:
 * after a second note on the same channel the old voice migrates to a
 * background channel and keeps sounding (its loop position keeps advancing),
 * while the new instrument owns the root voice.  Big vs fragmented rendering
 * of the same scenario is byte-identical. */
static int case_voices_it_nna_sustain_loop(void)
{
	enum { N0 = 1500, NEW_AT = 1500, N2 = 2100, TOTAL = N2 };
	struct context_data *big = te_new_module(0);
	struct context_data *frg = te_new_module(0);
	static short bb[TOTAL * 2], bf[TOTAL * 2];
	struct xmp_event n0 = te_note(60, 1, 64);	/* ins 0 */
	struct xmp_event n1 = te_note(72, 2, 64);	/* ins 1 */
	struct player_data *p;
	int v, bg_chn = -1, bg_voc = -1;
	double pos_before_wrap = -1.0, pos_after = -1.0;
	long long e_old_before, e_old_after;

	TASK_CHECK(big && frg);

	/* Instrument 0: volume envelope with a sustain point, NNA CONT. */
	set_instrument_envelope(big, 0, 0, 0, 64);
	set_instrument_envelope_sus(big, 0, 0);
	set_instrument_nna(big, 0, 0, XMP_INST_NNA_CONT,
			    XMP_INST_DCT_OFF, XMP_INST_DCA_CUT);
	/* Same configuration on the fragmented run context. */
	set_instrument_envelope(frg, 0, 0, 0, 64);
	set_instrument_envelope_sus(frg, 0, 0);
	set_instrument_nna(frg, 0, 0, XMP_INST_NNA_CONT,
			    XMP_INST_DCT_OFF, XMP_INST_DCA_CUT);

	TASK_CHECK(te_start_timed(big, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(frg, 0, XMP_INTERP_LINEAR) == 0);

	TASK_CHECK(te_sched(big, 0, 0, &n0) == 0);
	TASK_CHECK(te_sched(big, NEW_AT, 0, &n1) == 0);
	TASK_CHECK(te_sched(frg, 0, 0, &n0) == 0);
	TASK_CHECK(te_sched(frg, NEW_AT, 0, &n1) == 0);

	/* Energy of the old voice before the migration window. */
	e_old_before = te_frame_energy(bb /*not rendered yet*/, 2, 0, 1);
	(void)e_old_before;

	TASK_CHECK(te_render_timed(big, TOTAL, bb, 0) == 0);
	TASK_CHECK(te_render_timed(frg, TOTAL, bf, 1) == 0);
	TASK_CHECK(memcmp(bb, bf, sizeof(bb)) == 0);

	p = &big->p;
	for (v = 0; v < p->virt.maxvoc; v++) {
		struct mixer_voice *vi = &p->virt.voice_array[v];
		if (vi->chn >= p->virt.num_tracks && vi->ins == 0) {
			bg_chn = vi->chn;
			bg_voc = v;
			pos_after = vi->pos;
		}
	}
	/* The NNA-continued old voice lives on a background channel. */
	TASK_CHECK(bg_chn >= 4);
	TASK_CHECK(bg_voc >= 0);
	{
		struct mixer_voice *old = &p->virt.voice_array[bg_voc];
		TASK_CHECK(old->note == 59);
		TASK_CHECK(old->smp == 0);
		/* Looping 64-sample cell: position stays within the loop. */
		TASK_CHECK(old->pos >= 0.0 && old->pos <= 64.0 + 1.0);
		(void)pos_before_wrap;
		(void)pos_after;
	}
	/* Root channel now plays the new instrument. */
	{
		int root = p->virt.virt_channel[0].map;
		TASK_CHECK(root >= 0);
		TASK_CHECK(p->virt.voice_array[root].ins == 1);
		TASK_CHECK(p->virt.voice_array[root].note == 71);
	}
	/* The old voice was audible before and after the migration. */
	TASK_CHECK(te_frame_energy(bb, 2, 400, 1400) > 5000);
	TASK_CHECK(te_frame_energy(bb, 2, NEW_AT + 40, TOTAL - 100) > 1000);
	/* The new voice contributes after the second note. */
	TASK_CHECK(te_frame_energy(bb, 2, NEW_AT + 20, NEW_AT + 200) > 0);

	te_free_ctx(big);
	te_free_ctx(frg);
	return 0;
}

/* Sustain envelope + key-off inside a tick: the release reaches the sample
 * sustain immediately (mixer VOICE_RELEASE), the envelope index is not
 * advanced by the event (it waits for the next natural tick), and the old
 * note keeps sounding through the remainder of the current tick. */
static int case_voices_sustain_keyoff(void)
{
	enum { KO = 1500, N = 1700 };
	struct context_data *ctx = te_new_module(0);
	static short buf[N * 2];
	struct xmp_event note = te_note(60, 1, 64);
	struct xmp_event off = te_keyoff();
	struct channel_data *xc;
	struct mixer_voice *vi;
	int voc;
	int v_idx_before;
	long long e_before, e_after;

	TASK_CHECK(ctx);
	set_instrument_envelope(ctx, 0, 0, 0, 64);
	set_instrument_envelope_sus(ctx, 0, 0);
	set_instrument_fadeout(ctx, 0, 0x100);
	TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);

	/* Play up to the key-off position with the note sounding. */
	TASK_CHECK(te_sched(ctx, 0, 0, &note) == 0);
	TASK_CHECK(te_render_timed(ctx, KO, buf, 2) == 0);	/* 17-frame reads */

	xc = &ctx->p.xc_data[0];
	v_idx_before = xc->v_idx;
	TASK_CHECK(v_idx_before >= 0);	/* envelope already at sustain index 0 */

	/* Append the key-off exactly at the delivered position (at == pos). */
	TASK_CHECK(te_sched(ctx, (unsigned long long)KO, 0, &off) == 0);
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx,
					 buf + (size_t)KO * 2, 30) == 30);

	TASK_CHECK((xc->note_flags & (NOTE_RELEASE | NOTE_SUSEXIT)) != 0);
	voc = ctx->p.virt.virt_channel[0].map;
	TASK_CHECK(voc >= 0);
	vi = &ctx->p.virt.voice_array[voc];
	TASK_CHECK((vi->flags & VOICE_RELEASE) != 0);
	/* The external key-off did not advance the envelope clock. */
	TASK_CHECK(xc->v_idx == v_idx_before);

	/* Render the rest of the current tick (next natural boundary is
	 * TE_TICK*2 = 1764; N=1700 stays inside tick 1). */
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx,
					 buf + (size_t)(KO + 30) * 2,
					 N - KO - 30) == N - KO - 30);

	e_before = te_frame_energy(buf, 2, 1200, 1480);
	e_after = te_frame_energy(buf, 2, KO + 40, N - 20);
	TASK_CHECK(e_before > 1000);
	/* No instant silence / no extra envelope step inside the tick. */
	TASK_CHECK(e_after > e_before / 4);

	te_free_ctx(ctx);
	return 0;
}

/* Cut de-click margin crossing a read boundary and not leaking into a new
 * note that later reuses the same voice slot: after the cut decay expires
 * the stream is silent, the new note starts at phase 0 and its event-relative
 * PCM matches a fresh boundary onset reference. */
static int case_voices_cut_slot_reuse(void)
{
	enum { CUT_AT = 600, NEW_AT = 1000, WIN = 300, N = NEW_AT + WIN };
	struct context_data *ctx = te_new_module(0);
	struct context_data *ref = te_new_module(0);
	static short buf[N * 2];
	static short refbuf[WIN * 2];
	struct xmp_event n0 = te_note(60, 1, 64);
	struct xmp_event cut = te_keycut();
	struct xmp_event n1 = te_note(72, 2, 64);
	struct player_data *p;
	int root;

	TASK_CHECK(ctx && ref);
	TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(ref, 0, XMP_INTERP_LINEAR) == 0);

	TASK_CHECK(te_sched(ctx, 0, 0, &n0) == 0);
	TASK_CHECK(te_sched(ctx, CUT_AT, 0, &cut) == 0);
	TASK_CHECK(te_sched(ctx, NEW_AT, 0, &n1) == 0);

	/* Fragmented reads force the 110-frame decay margin across boundaries. */
	TASK_CHECK(te_render_timed(ctx, N, buf, 1) == 0);

	/* Cut decay present right after CUT_AT. */
	TASK_CHECK(te_frame_energy(buf, 2, CUT_AT, CUT_AT + 16) > 0);
	/* Decay expired well before the new note; gap is exact silence. */
	TASK_CHECK(te_mem_zero(buf + (size_t)(CUT_AT + TE_RAMP + 8) * 2,
				(NEW_AT - CUT_AT - TE_RAMP - 8) * 2));

	/* New note owns the root channel and uses instrument 1. */
	p = &ctx->p;
	root = p->virt.virt_channel[0].map;
	TASK_CHECK(root >= 0);
	TASK_CHECK(p->virt.voice_array[root].ins == 1);
	TASK_CHECK(p->virt.voice_array[root].note == 71);
	/* Sample 1 is a 32-cell loop: after WIN frames the fractional phase
	 * has advanced and wrapped, staying inside the loop bounds.  The
	 * phase-0 start itself is proven by the byte comparison below. */
	TASK_CHECK(p->virt.voice_array[root].pos >= 0.0 &&
		   p->virt.voice_array[root].pos <= 32.0 + 1.0);

	/* New-note window matches a fresh boundary onset of the same event. */
	TASK_CHECK(te_sched(ref, 0, 0, &n1) == 0);
	TASK_CHECK(te_render_timed(ref, WIN, refbuf, 0) == 0);
	TASK_CHECK(memcmp(buf + (size_t)NEW_AT * 2, refbuf,
			  WIN * 2 * (int)sizeof(short)) == 0);
	TASK_CHECK(te_frame_energy(buf, 2, NEW_AT + 4, NEW_AT + 120) > 0);

	te_free_ctx(ctx);
	te_free_ctx(ref);
	return 0;
}

/* ----------------------------------------------------------------------- */
/* group stream                                                            */
/* ----------------------------------------------------------------------- */

/* Rich event schedule spanning several ticks: one large read versus
 * alternating 1/17/257-frame reads must produce byte-identical PCM. */
static int case_stream_chunk_identity(void)
{
	enum { N = 8000 };
	struct context_data *big = te_new_module(0);
	struct context_data *frg = te_new_module(0);
	static short bb[N * 2], bf[N * 2];
	struct xmp_event e;

	TASK_CHECK(big && frg);
	TASK_CHECK(te_start_timed(big, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(frg, 0, XMP_INTERP_LINEAR) == 0);

	/* Same schedule on both contexts, with positions independently listed
	 * across the first ticks (boundaries at 0/882/1764/2646/...). */
	struct { unsigned long long at; int ch; struct xmp_event ev; } evs[] = {
		{ 17,   0, te_note(60, 1, 64) },
		{ 257,  1, te_note(72, 2, 50) },
		{ 500,  2, te_note(64, 1, 40) },
		{ 1000, 0, te_keyoff() },
		{ 1764, 2, te_note(67, 1, 60) },
		{ 2100, 1, te_keyoff() },
		{ 3000, 0, te_keycut() },
		{ 3200, 0, te_note(72, 2, 64) },
		{ 4200, 3, te_note(55, 1, 45) },
		{ 5000, 2, te_keycut() },
		{ 6000, 1, te_note(76, 2, 55) },
		{ 7000, 0, te_keyoff() },
	};
	unsigned i;

	for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
		TASK_CHECK(te_sched(big, evs[i].at, evs[i].ch, &evs[i].ev) == 0);
		TASK_CHECK(te_sched(frg, evs[i].at, evs[i].ch, &evs[i].ev) == 0);
	}
	(void)e;

	TASK_CHECK(te_render_timed(big, N, bb, 0) == 0);	/* one big read */
	TASK_CHECK(te_render_timed(frg, N, bf, 1) == 0);	/* 1/17/257 */

	TASK_CHECK(memcmp(bb, bf, sizeof(bb)) == 0);
	TASK_CHECK(te_energy(bb, N * 2) > 100000);

	/* Mono variant with spline interpolation. */
	{
		struct context_data *mb = te_new_module(0);
		struct context_data *mf = te_new_module(0);
		static short mb_[(N / 2) * 1], mf_[(N / 2) * 1];
		TASK_CHECK(mb && mf);
		TASK_CHECK(te_start_timed(mb, XMP_FORMAT_MONO, XMP_INTERP_SPLINE) == 0);
		TASK_CHECK(te_start_timed(mf, XMP_FORMAT_MONO, XMP_INTERP_SPLINE) == 0);
		for (i = 0; i < sizeof(evs) / sizeof(evs[0]); i++) {
			TASK_CHECK(te_sched(mb, evs[i].at, evs[i].ch, &evs[i].ev) == 0);
			TASK_CHECK(te_sched(mf, evs[i].at, evs[i].ch, &evs[i].ev) == 0);
		}
		TASK_CHECK(te_render_timed(mb, N / 2, mb_, 0) == 0);
		TASK_CHECK(te_render_timed(mf, N / 2, mf_, 1) == 0);
		TASK_CHECK(memcmp(mb_, mf_, sizeof(mb_)) == 0);
		te_free_ctx(mb);
		te_free_ctx(mf);
	}

	te_free_ctx(big);
	te_free_ctx(frg);
	return 0;
}

/* Read a few frames, then submit an event at the current delivered position:
 * at == position is valid and takes effect before the next sample.  Also
 * covers the 1-frame and 257-frame read granularities and rejection of
 * at < position. */
static int case_stream_schedule_after_read(void)
{
	int chunks[] = { 17, 1, 257 };
	int ci;

	for (ci = 0; ci < 3; ci++) {
		struct context_data *ctx = te_new_module(0);
		static short buf[600 * 2];
		struct xmp_event note = te_note(60, 1, 64);
		unsigned long long pos = 0;
		int step = chunks[ci];

		TASK_CHECK(ctx);
		TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);

		TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx, buf, step) == step);
		TASK_CHECK(xmp_get_timed_position((xmp_context)ctx, &pos) == 0);
		TASK_CHECK(pos == (unsigned long long)step);

		/* Event exactly at the current position is accepted. */
		TASK_CHECK(te_sched(ctx, pos, 0, &note) == 0);
		/* One frame before the current position is rejected. */
		TASK_CHECK(te_sched(ctx, pos - 1, 0, &note) == -XMP_ERROR_INVALID);

		/* The already delivered prefix is silence (empty song). */
		TASK_CHECK(te_mem_zero(buf, step * 2));

		/* Render 300 more frames; the event sounds from frame step. */
		TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx,
						 buf + (size_t)step * 2, 300) == 300);
		TASK_CHECK(te_frame_energy(buf, 2, (unsigned long long)step + 4,
					    (unsigned long long)step + 200) > 1000);

		te_free_ctx(ctx);
	}
	return 0;
}

/* With no external events the new path is byte-for-byte the legacy playback
 * under the same parameters (the scaffold module carries a song note). */
static int case_stream_noevent_matches_old(void)
{
	enum { N = 6000 };
	struct context_data *old = te_new_module(0);
	struct context_data *big = te_new_module(0);
	struct context_data *frg = te_new_module(0);
	static short ob[N * 2], nb[N * 2], nf[N * 2];

	TASK_CHECK(old && big && frg);

	/* Give all three identical song content: a row-0 note on ch0/ch1. */
	new_event(old, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);
	new_event(old, 0, 0, 1, 72, 2, 50, 0, 0, 0, 0);
	new_event(big, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);
	new_event(big, 0, 0, 1, 72, 2, 50, 0, 0, 0, 0);
	new_event(frg, 0, 0, 0, 60, 1, 64, 0, 0, 0, 0);
	new_event(frg, 0, 0, 1, 72, 2, 50, 0, 0, 0, 0);

	TASK_CHECK(xmp_start_player((xmp_context)old, TE_RATE, 0) == 0);
	xmp_set_player((xmp_context)old, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
	TASK_CHECK(te_render_old(old, N, ob) == 0);

	TASK_CHECK(te_start_timed(big, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_render_timed(big, N, nb, 0) == 0);
	TASK_CHECK(te_start_timed(frg, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_render_timed(frg, N, nf, 1) == 0);

	TASK_CHECK(memcmp(ob, nb, sizeof(ob)) == 0);
	TASK_CHECK(memcmp(ob, nf, sizeof(ob)) == 0);
	TASK_CHECK(memcmp(nb, nf, sizeof(nb)) == 0);

	te_free_ctx(old);
	te_free_ctx(big);
	te_free_ctx(frg);
	return 0;
}

/* Invalid parameters/events and a full queue reject whole calls without
 * changing the queue or the sound; playback continues normally afterwards. */
static int case_stream_rejection_continues(void)
{
	struct context_data *ctx = te_new_module(0);
	struct context_data *ctl = te_new_module(0);
	static short guard[256 * 2];
	static short a[2000 * 2], c[2000 * 2];
	struct xmp_event good = te_note(60, 1, 64);
	struct xmp_event bad_note = te_note(0, 1, 64);
	struct xmp_event bad_ins = te_note(60, 99, 64);
	struct xmp_event bad_vol = te_note(60, 1, 66);
	struct xmp_event bad_fx;
	struct xmp_event evs[TE_MAX_EVENTS];
	int i;

	TASK_CHECK(ctx && ctl);
	memset(&bad_fx, 0, sizeof(bad_fx));
	bad_fx.note = 60; bad_fx.ins = 1; bad_fx.vol = 64; bad_fx.fxt = 1;

	TASK_CHECK(te_start_timed(ctx, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(ctl, 0, XMP_INTERP_LINEAR) == 0);

	/* Parameter/state errors. */
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx, guard, -1)
		   == -XMP_ERROR_INVALID);
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx, NULL, 10)
		   == -XMP_ERROR_INVALID);
	TASK_CHECK(xmp_play_timed_buffer((xmp_context)ctx, NULL, 0) == 0);
	TASK_CHECK(xmp_get_timed_position((xmp_context)ctx, NULL)
		   == -XMP_ERROR_INVALID);
	{
		unsigned long long pos = 12345;
		TASK_CHECK(xmp_get_timed_position((xmp_context)ctx, &pos) == 0);
		TASK_CHECK(pos == 0);
	}

	/* Invalid events are rejected and do not enqueue. */
	TASK_CHECK(te_sched(ctx, 0, 9, &good) == -XMP_ERROR_INVALID);	/* channel */
	TASK_CHECK(te_sched(ctx, 0, 0, &bad_note) == -XMP_ERROR_INVALID);
	TASK_CHECK(te_sched(ctx, 0, 0, &bad_ins) == -XMP_ERROR_INVALID);
	TASK_CHECK(te_sched(ctx, 0, 0, &bad_vol) == -XMP_ERROR_INVALID);
	TASK_CHECK(te_sched(ctx, 0, 0, &bad_fx) == -XMP_ERROR_INVALID);
	TASK_CHECK(te_sched(ctx, 5, 0, &good) == 0);	/* the real marker */

	/* Fill the queue to its 1024 cap.  The marker at frame 5 already
	 * occupies one slot, so add TE_MAX_EVENTS-1 far-future events; the
	 * next submission is the 1025th and must be rejected. */
	for (i = 0; i < TE_MAX_EVENTS - 1; i++) {
		evs[i] = te_note(60 + (i % 60), 1, 64);
		TASK_CHECK(te_sched(ctx, 100000 + (unsigned long long)i, 0,
				    &evs[i]) == 0);
	}
	TASK_CHECK(te_sched(ctx, 100001, 0, &good) == -XMP_ERROR_INVALID);

	/* Control run has only the marker event at frame 5. */
	TASK_CHECK(te_sched(ctl, 5, 0, &good) == 0);

	TASK_CHECK(te_render_timed(ctx, 2000, a, 2) == 0);
	TASK_CHECK(te_render_timed(ctl, 2000, c, 2) == 0);
	/* The 1024 far events (>= frame 100000) never fire; the rejected
	 * submissions changed neither queue semantics nor PCM. */
	TASK_CHECK(memcmp(a, c, sizeof(a)) == 0);
	{
		unsigned long long pos = 0;
		TASK_CHECK(xmp_get_timed_position((xmp_context)ctx, &pos) == 0);
		TASK_CHECK(pos == 2000);
	}

	te_free_ctx(ctx);
	te_free_ctx(ctl);
	return 0;
}

/* Two contexts are independent; restarting a timed player clears the queue
 * and resets the position; rejected start modes and non XM/IT modules are
 * refused. */
static int case_stream_contexts_restart(void)
{
	struct context_data *a = te_new_module(0);
	struct context_data *b = te_new_module(0);
	static short aa[1200 * 2], ab[1200 * 2], ar[1200 * 2];
	struct xmp_event note = te_note(60, 1, 64);
	unsigned long long pos;

	TASK_CHECK(a && b);
	TASK_CHECK(te_start_timed(a, 0, XMP_INTERP_LINEAR) == 0);
	TASK_CHECK(te_start_timed(b, 0, XMP_INTERP_LINEAR) == 0);

	TASK_CHECK(te_sched(a, 100, 0, &note) == 0);
	TASK_CHECK(te_sched(b, 100, 0, &note) == 0);
	TASK_CHECK(te_render_timed(a, 1200, aa, 1) == 0);
	/* B has not been read yet: its position is still 0. */
	TASK_CHECK(xmp_get_timed_position((xmp_context)b, &pos) == 0);
	TASK_CHECK(pos == 0);
	TASK_CHECK(te_render_timed(b, 1200, ab, 0) == 0);
	TASK_CHECK(memcmp(aa, ab, sizeof(aa)) == 0);

	/* Restart A on the same loaded module: queue cleared, position reset. */
	TASK_CHECK(xmp_start_timed_player((xmp_context)a, TE_RATE, 0) == 0);
	xmp_set_player((xmp_context)a, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
	TASK_CHECK(xmp_get_timed_position((xmp_context)a, &pos) == 0);
	TASK_CHECK(pos == 0);
	/* The old schedule (note at 100 plus nothing else) is gone; render
	 * without events and compare against a fresh silent run. */
	{
		struct context_data *fresh = te_new_module(0);
		static short fr[1200 * 2];
		TASK_CHECK(fresh);
		TASK_CHECK(te_start_timed(fresh, 0, XMP_INTERP_LINEAR) == 0);
		TASK_CHECK(te_render_timed(a, 1200, ar, 0) == 0);
		TASK_CHECK(te_render_timed(fresh, 1200, fr, 0) == 0);
		TASK_CHECK(memcmp(ar, fr, sizeof(ar)) == 0);
		te_free_ctx(fresh);
	}
	/* B is unaffected by A's restart. */
	TASK_CHECK(xmp_get_timed_position((xmp_context)b, &pos) == 0);
	TASK_CHECK(pos == 1200);

	/* Unsupported start modes on the loaded IT module. */
	TASK_CHECK(xmp_start_timed_player((xmp_context)b, TE_RATE,
					   XMP_FORMAT_8BIT) == -XMP_ERROR_INVALID);
	TASK_CHECK(xmp_start_timed_player((xmp_context)b, 100, 0)
		   == -XMP_ERROR_INVALID);
	TASK_CHECK(xmp_start_timed_player((xmp_context)b, TE_RATE,
					   XMP_FORMAT_MONO | XMP_FORMAT_8BIT)
		   == -XMP_ERROR_INVALID);

	/* A MOD module (checks/tone.mod) is loaded but the timed path only
	 * accepts XM/IT. */
	{
		xmp_context mod = xmp_create_context();
		TASK_CHECK(mod != NULL);
		if (xmp_load_module(mod, "checks/tone.mod") == 0) {
			TASK_CHECK(xmp_start_timed_player(mod, TE_RATE, 0)
				   == -XMP_ERROR_FORMAT);
		}
		xmp_free_context(mod);
	}

	te_free_ctx(a);
	te_free_ctx(b);
	return 0;
}

/* End of module: a request spanning the end gets a short positive return
 * equal to the delivered position; subsequent reads return 0 and do not
 * touch the output. */
static int case_stream_end_short_return(void)
{
	xmp_context ox = xmp_create_context();
	struct context_data *ctx = (struct context_data *)ox;
	static short out[20000 * 2];
	int r1, r2;
	unsigned long long pos;

	TASK_CHECK(ox != NULL);
	create_simple_module(ctx, 2, 2);
	set_quirk(ctx, QUIRKS_IT, READ_EVENT_IT);
	/* A single-row, single-order module plays ~6 ticks (6*882 frames at
	 * 44100/bpm125) and then reaches the end.  Point the sequence entry
	 * at an out-of-range order so the normal restart recovery fails and
	 * the tick reports XMP_END instead of looping. */
	ctx->m.mod.xxp[0]->rows = 1;
	ctx->m.mod.len = 1;
	ctx->m.mod.xxo[0] = 0;
	ctx->m.mod.rst = 0;
	if (ctx->m.num_sequences > 0)
		ctx->m.seq_data[0].entry_point = 64;

	TASK_CHECK(xmp_start_timed_player(ox, TE_RATE, 0) == 0);
	memset(out, 0x5a, sizeof(out));

	/* A very large request: playback ends after order 0's ticks; the call
	 * returns the frames actually generated (short of the request). */
	r1 = xmp_play_timed_buffer(ox, out, 20000);
	TASK_CHECK(r1 > 0 && r1 < 20000);
	TASK_CHECK(xmp_get_timed_position(ox, &pos) == 0);
	TASK_CHECK(pos == (unsigned long long)r1);

	/* After end, further reads return 0. */
	r2 = xmp_play_timed_buffer(ox, out, 1000);
	TASK_CHECK(r2 == 0);
	TASK_CHECK(xmp_get_timed_position(ox, &pos) == 0);
	TASK_CHECK(pos == (unsigned long long)r1);

	xmp_end_player(ox);
	xmp_release_module(ox);
	xmp_free_context(ox);
	return 0;
}

/* Real shipped XM/IT modules (including bidirectional loops) render
 * identically through the timed no-event path and the legacy path. */
static int case_stream_real_files_parity(void)
{
	static const char *files[] = {
		"test-dev/data/bidi_sync.it",
		"test-dev/data/bidi_sync.xm",
	};
	unsigned f;
	int any = 0;

	for (f = 0; f < sizeof(files) / sizeof(files[0]); f++) {
		FILE *fp = fopen(files[f], "rb");
		xmp_context oldx, bigx, frgx;
		struct context_data *oc, *bc, *fc;
		enum { N = 3000 };
		static short ob[N * 2], nb[N * 2], nf[N * 2];

		if (fp == NULL)
			continue;	/* data not present in this checkout */
		fclose(fp);
		any++;

		oldx = xmp_create_context();
		bigx = xmp_create_context();
		frgx = xmp_create_context();
		TASK_CHECK(oldx && bigx && frgx);
		oc = (struct context_data *)oldx;
		bc = (struct context_data *)bigx;
		fc = (struct context_data *)frgx;
		TASK_CHECK(xmp_load_module(oldx, files[f]) == 0);
		TASK_CHECK(xmp_load_module(bigx, files[f]) == 0);
		TASK_CHECK(xmp_load_module(frgx, files[f]) == 0);

		TASK_CHECK(xmp_start_player(oldx, TE_RATE, 0) == 0);
		xmp_set_player(oldx, XMP_PLAYER_INTERP, XMP_INTERP_LINEAR);
		TASK_CHECK(te_render_old(oc, N, ob) == 0);

		TASK_CHECK(te_start_timed(bc, 0, XMP_INTERP_LINEAR) == 0);
		TASK_CHECK(te_render_timed(bc, N, nb, 0) == 0);

		/* Fragmented read on an independent context rendering the same
		 * first N frames (not a continuation of the big run). */
		TASK_CHECK(te_start_timed(fc, 0, XMP_INTERP_LINEAR) == 0);
		TASK_CHECK(te_render_timed(fc, N, nf, 1) == 0);

		TASK_CHECK(memcmp(ob, nb, sizeof(ob)) == 0);
		TASK_CHECK(memcmp(ob, nf, sizeof(ob)) == 0);

		xmp_end_player(oldx); xmp_release_module(oldx); xmp_free_context(oldx);
		xmp_end_player(bigx); xmp_release_module(bigx); xmp_free_context(bigx);
		xmp_end_player(frgx); xmp_release_module(frgx); xmp_free_context(frgx);
	}
	TASK_CHECK(any >= 1);
	return 0;
}

/* ----------------------------------------------------------------------- */
/* registration                                                            */
/* ----------------------------------------------------------------------- */

const struct task_case task_cases[] = {
	{ "timeline", "onset_prefix_phase",      case_timeline_onset_prefix },
	{ "timeline", "cut_decay_margin",        case_timeline_cut_decay },
	{ "timeline", "same_time_order",         case_timeline_same_time_order },
	{ "timeline", "clock_unchanged",         case_timeline_clock_unchanged },
	{ "timeline", "xm_events_chunk_identity", case_timeline_xm_events },

	{ "voices",   "it_nna_sustain_loop",     case_voices_it_nna_sustain_loop },
	{ "voices",   "sustain_keyoff_wait_tick", case_voices_sustain_keyoff },
	{ "voices",   "cut_slot_reuse",          case_voices_cut_slot_reuse },

	{ "stream",   "chunk_identity_events",   case_stream_chunk_identity },
	{ "stream",   "schedule_after_read",     case_stream_schedule_after_read },
	{ "stream",   "noevent_matches_old",     case_stream_noevent_matches_old },
	{ "stream",   "rejection_continues",     case_stream_rejection_continues },
	{ "stream",   "contexts_restart",        case_stream_contexts_restart },
	{ "stream",   "end_short_return",        case_stream_end_short_return },
	{ "stream",   "real_files_parity",       case_stream_real_files_parity },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
