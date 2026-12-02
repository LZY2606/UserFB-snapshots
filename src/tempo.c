/* Extended Module Player
 * Copyright (C) 1996-2026 Claudio Matsuoka and Hipolito Carraro Jr
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

/*
 * Offline tempo/beat table export.
 *
 * The walker below reproduces the default player's tick-accurate sequencing
 * for one sequence without opening an audio device or touching the mixer.
 * Flow effects are dispatched through the same libxmp_process_pattern_*
 * helpers used by scan.c and player.c, and each tick's integer output frame
 * range uses libxmp_mixer_get_ticksize(), i.e. the exact truncating
 * calculation the soft mixer performs for that tick's BPM.
 *
 * The end boundary mirrors check_end_of_module()/next_order() in player.c
 * using the scan data attached to the loaded context, so the exported span
 * matches the frames a second, independently driven context would render.
 * All simulation state is private; the caller's context is only read.
 */

#include "common.h"
#include "effects.h"
#include "player.h"
#include "mixer.h"

/* Walk termination reasons */
#define TEMPO_STOP_LOOP		0	/* Sequence loop/end boundary reached */
#define TEMPO_STOP_END		1	/* No valid next order (player would END) */
#define TEMPO_STOP_LIMIT	2	/* Caller max_ticks reached */
#define TEMPO_STOP_OOM		3	/* Allocation failure */
#define TEMPO_STOP_BAD		4	/* Unusable tempo/frame calculation */

struct tempo_walker {
	struct context_data *ctx;
	struct xmp_module *mod;
	int rate;
	int seq;
	int max_ticks;

	/* Sequencer state mirroring struct player_data fields */
	int ord;
	int row;
	int speed;
	int bpm;
	int end_point;

	struct flow_control flow;
	struct pattern_loop *loops;
	int **access;		/* access[order][row] cell visit counters */

	/* Generated table (dynamic array) */
	struct xmp_tempo_tick *items;
	int n;
	int alloc;
	long long frames;
};

static int tempo_skip_invalid(struct tempo_walker *w)
{
	struct module_data *m = &w->ctx->m;
	struct xmp_module *mod = w->mod;
	(void)m;	/* HAS_QUIRK expands against m */

	if (w->ord < 0)
		w->ord = 0;

	for (;;) {
		if (w->ord >= mod->len ||
		    (HAS_QUIRK(QUIRK_MARKER) &&
		     mod->xxo[w->ord] == XMP_MARK_END)) {
			return -1;
		}
		if (mod->xxo[w->ord] < mod->pat)
			break;
		w->ord++;
	}
	return 0;
}

/* Mirror player.c next_order() for the flow-relevant state. */
static int tempo_next_order(struct tempo_walker *w)
{
	struct context_data *ctx = w->ctx;
	struct module_data *m = &ctx->m;
	struct xmp_module *mod = w->mod;
	struct flow_control *f = &w->flow;
	int i;

	w->ord++;

	if (tempo_skip_invalid(w) < 0) {
		/* Restart module / sequence entry point */
		if (mod->rst > mod->len ||
		    mod->xxo[mod->rst] >= mod->pat ||
		    w->ord < m->seq_data[w->seq].entry_point) {
			w->ord = m->seq_data[w->seq].entry_point;
		} else if (libxmp_get_sequence(ctx, mod->rst) == w->seq) {
			w->ord = mod->rst;
		} else {
			w->ord = m->seq_data[w->seq].entry_point;
		}

		if (tempo_skip_invalid(w) < 0)
			return -1;
	}

	f->num_rows = mod->xxp[mod->xxo[w->ord]]->rows;
	if (f->jumpline >= f->num_rows)
		f->jumpline = 0;
	w->row = f->jumpline;
	f->jumpline = 0;

	/* Position change resets loop vars for formats with that flow mode. */
	if (HAS_FLOW_MODE(FLOW_LOOP_PATTERN_RESET)) {
		f->loop_start = -1;
		f->loop_count = 0;
		for (i = 0; i < mod->chn; i++) {
			f->loop[i].start = 0;
			f->loop[i].count = 0;
		}
	}

	return 0;
}

/* Apply the sequencing/clock effects of one event slot.  Only effects that
 * can change order/row flow or the tick clock are needed for the table; the
 * remaining effects only touch voices and are irrelevant to the timeline.
 * Slot processing order for FT2/XM is secondary slot then primary slot,
 * matching read_event_ft2(). */
static void tempo_process_slot(struct tempo_walker *w, int fxt, int fxp,
			       int chn, int row)
{
	struct context_data *ctx = w->ctx;
	struct module_data *m = &ctx->m;
	struct flow_control *f = &w->flow;

	if (fxt == 0)
		return;

	switch (fxt) {
	case FX_JUMP:
		libxmp_process_pattern_jump(ctx, f, fxp);
		break;

	case FX_BREAK: {
		int parm = 10 * MSN(fxp) + LSN(fxp);
		libxmp_process_pattern_break(ctx, f, parm);
		break;
	}

	case FX_EXTENDED:
		switch (MSN(fxp)) {
		case EX_PATTERN_LOOP:
			libxmp_process_pattern_loop(ctx, f, chn, row, LSN(fxp));
			break;
		case EX_PATT_DELAY:
			/* effects.c fx_patt_delay: for FT2 the delay is
			 * always assigned (unlike ST3 which has memory). */
			f->delay = LSN(fxp);
			break;
		default:
			break;
		}
		break;

	case FX_SPEED:
		if (HAS_QUIRK(QUIRK_NOBPM) || (ctx->p.flags & XMP_FLAGS_VBLANK)) {
			if (fxp)
				w->speed = fxp;
		} else if (fxp < 0x20) {
			if (fxp)
				w->speed = fxp;
		} else {
			int min_bpm = (int)(0.5 + m->time_factor *
					    XMP_MIN_BPM / 10);
			if (fxp < min_bpm)
				fxp = min_bpm;
			w->bpm = fxp;
		}
		break;

	case FX_S3M_SPEED:
		if (fxp)
			w->speed = fxp;
		break;

	case FX_S3M_BPM: {
		int min_bpm = (int)(0.5 + m->time_factor * XMP_MIN_BPM / 10);
		if (fxp < min_bpm)
			fxp = min_bpm;
		w->bpm = fxp;
		break;
	}

	default:
		break;
	}
}

/* Read all events of a row and update the private flow/clock state.  Mirrors
 * the effect-relevant part of player.c read_row()/read_event_ft2(). */
static void tempo_read_row(struct tempo_walker *w, int pat, int row)
{
	struct module_data *m = &w->ctx->m;
	struct xmp_module *mod = w->mod;
	int chn;
	(void)m;	/* TRACK_NUM expands against m */

	for (chn = 0; chn < mod->chn; chn++) {
		struct xmp_track *trk = mod->xxt[TRACK_NUM(pat, chn)];
		const struct xmp_event *e;
		struct xmp_event empty;

		if (row < trk->rows) {
			e = &trk->event[row];
		} else {
			memset(&empty, 0, sizeof(empty));
			e = &empty;
		}

		/* XM keeps its single effect in the primary slot; the
		 * secondary slot is only used by volume-column translations. */
		tempo_process_slot(w, e->f2t, e->f2p, chn, row);
		tempo_process_slot(w, e->fxt, e->fxp, chn, row);
	}
}

static int tempo_append(struct tempo_walker *w, int ord, int pat, int row,
			int access, int tick, int ticksize)
{
	struct xmp_tempo_tick *e;

	if (w->n >= w->max_ticks)
		return TEMPO_STOP_LIMIT;

	if (w->n == w->alloc) {
		int new_alloc = w->alloc ? w->alloc * 2 : 64;
		struct xmp_tempo_tick *p;

		if (new_alloc <= w->alloc ||
		    (size_t)new_alloc > (size_t)INT_MAX / sizeof(*p))
			return TEMPO_STOP_OOM;
		p = (struct xmp_tempo_tick *)realloc(w->items,
					    new_alloc * sizeof(*p));
		if (p == NULL)
			return TEMPO_STOP_OOM;
		w->items = p;
		w->alloc = new_alloc;
	}

	e = &w->items[w->n++];
	e->order = ord;
	e->pattern = pat;
	e->row = row;
	e->access = access;
	e->tick = tick;
	e->speed = w->speed;
	e->bpm = w->bpm;
	if (w->frames > (long long)INT_MAX ||
	    w->frames + ticksize > (long long)INT_MAX)
		return TEMPO_STOP_BAD;
	e->frame_start = (int)w->frames;
	w->frames += ticksize;
	e->frame_end = (int)w->frames;

	return TEMPO_STOP_LOOP;
}

static int tempo_run(struct tempo_walker *w)
{
	struct context_data *ctx = w->ctx;
	struct module_data *m = &ctx->m;
	struct xmp_module *mod = w->mod;
	struct scan_data *sd = &ctx->p.scan[w->seq];
	struct ord_data *oinfo;
	int i;

	w->access = (int **)calloc(mod->len, sizeof(int *));
	if (w->access == NULL)
		return TEMPO_STOP_OOM;

	for (i = 0; i < mod->len; i++) {
		int pat_idx = mod->xxo[i];
		int rows = (pat_idx < mod->pat && mod->xxp[pat_idx] != NULL)
			? mod->xxp[pat_idx]->rows : 0;
		if (rows > 0) {
			w->access[i] = (int *)calloc((size_t)rows, sizeof(int));
			if (w->access[i] == NULL)
				return TEMPO_STOP_OOM;
		}
	}

	w->loops = (struct pattern_loop *)calloc(MAX(1, mod->chn),
						  sizeof(struct pattern_loop));
	if (w->loops == NULL)
		return TEMPO_STOP_OOM;
	for (i = 0; i < mod->chn; i++) {
		w->loops[i].start = 0;
		w->loops[i].count = 0;
	}

	memset(&w->flow, 0, sizeof(w->flow));
	w->flow.loop = w->loops;
	w->flow.loop_dest = -1;
	w->flow.loop_param = -1;
	w->flow.loop_start = -1;
	w->flow.jump = -1;

	/* Start at the sequence entry point, skipping invalid orders the
	 * same way xmp_start_player() does. */
	w->ord = m->seq_data[w->seq].entry_point;
	if (tempo_skip_invalid(w) < 0)
		return TEMPO_STOP_END;

	w->row = 0;
	w->flow.num_rows = mod->xxp[mod->xxo[w->ord]]->rows;
	w->end_point = sd->num;

	/* Initial tempo comes from the scanned order info, exactly as
	 * update_from_ord_info() does when the player starts. */
	oinfo = &m->xxo_info[w->ord];
	if (oinfo->speed)
		w->speed = oinfo->speed;
	else
		w->speed = mod->spd;
	w->bpm = oinfo->bpm ? oinfo->bpm : mod->bpm;
	if (w->speed <= 0)
		w->speed = mod->spd;
	if (w->bpm <= 0)
		w->bpm = mod->bpm;

	for (;;) {
		int pat, num_rows, access, row_ticks, ticksize, t, rc;

		if (w->n >= w->max_ticks)
			return TEMPO_STOP_LIMIT;

		pat = mod->xxo[w->ord];
		if (pat >= mod->pat || mod->xxp[pat] == NULL)
			return TEMPO_STOP_END;
		num_rows = mod->xxp[pat]->rows;
		if (w->row < 0 || w->row >= num_rows)
			w->row = 0;

		/* check_end_of_module() runs at the first tick of every row,
		 * before the row events are read.  When the end counter is
		 * already zero the player increments loop_count on this tick:
		 * that rollover tick is the export boundary and is not emitted. */
		if (w->ord == sd->ord && w->row == sd->row) {
			if (w->end_point == 0)
				return TEMPO_STOP_LOOP;
			w->end_point--;
		}

		if (w->access[w->ord] == NULL)
			return TEMPO_STOP_BAD;
		access = ++w->access[w->ord][w->row];

		/* Read the row effects to establish this visit's clock and
		 * flow state (speed/BPM/delay/jump/loop). */
		tempo_read_row(w, pat, w->row);

		/* A row lasts speed * (1 + pattern delay) ticks; the player
		 * uses the same threshold in xmp_play_frame(). */
		row_ticks = w->speed * (1 + w->flow.delay);
		if (row_ticks <= 0)
			row_ticks = w->speed > 0 ? w->speed : 1;

		ticksize = libxmp_mixer_get_ticksize(w->rate,
				m->time_factor, m->rrate, w->bpm);
		if (ticksize <= 0)
			return TEMPO_STOP_BAD;

		for (t = 0; t < row_ticks; t++) {
			rc = tempo_append(w, w->ord, pat, w->row, access, t,
					  ticksize);
			if (rc != TEMPO_STOP_LOOP)
				return rc;
		}

		/* Advance to the next row/order exactly like next_row(). */
		w->flow.loop_param = -1;

		if (w->flow.pbreak) {
			w->flow.pbreak = 0;
			w->flow.loop_dest = -1;

			if (w->flow.jump != -1) {
				w->ord = w->flow.jump - 1;
				w->flow.jump = -1;
			}

			if (tempo_next_order(w) < 0)
				return TEMPO_STOP_END;
		} else {
			/* XM/FT2 pattern delay stretches the current row via
			 * flow.delay; the IT rowdelay counter is always zero
			 * for XM modules. */
			w->row++;

			if (w->flow.loop_dest >= 0) {
				w->row = w->flow.loop_dest;
				w->flow.loop_dest = -1;
			}

			if (w->row >= num_rows) {
				if (tempo_next_order(w) < 0)
					return TEMPO_STOP_END;
			}
		}

		w->flow.delay = 0;
	}
}

static void tempo_free(struct tempo_walker *w)
{
	int i;

	if (w->access != NULL) {
		for (i = 0; i < w->mod->len; i++)
			free(w->access[i]);
		free(w->access);
	}
	free(w->loops);
	free(w->items);
}

int xmp_tempo_table(xmp_context opaque, int rate, int sequence,
		     struct xmp_tempo_tick *table, int capacity,
		     int max_ticks, int *count)
{
	struct context_data *ctx = (struct context_data *)opaque;
	struct tempo_walker w;
	int stop;
	int ret = 0;

	if (count == NULL)
		return -XMP_ERROR_INVALID;
	*count = 0;

	if (ctx == NULL)
		return -XMP_ERROR_INVALID;
	if (ctx->state < XMP_STATE_LOADED)
		return -XMP_ERROR_STATE;
	if (rate < XMP_MIN_SRATE || rate > XMP_MAX_SRATE)
		return -XMP_ERROR_INVALID;
	if (max_ticks <= 0)
		return -XMP_ERROR_INVALID;
	if (sequence < 0 || sequence >= ctx->m.num_sequences)
		return -XMP_ERROR_INVALID;
	if (table != NULL && capacity < 0)
		return -XMP_ERROR_INVALID;
	/* A non-NULL buffer with no capacity cannot hold anything. */
	if (table != NULL && capacity == 0)
		return -XMP_ERROR_INVALID;

	memset(&w, 0, sizeof(w));
	w.ctx = ctx;
	w.mod = &ctx->m.mod;
	w.rate = rate;
	w.seq = sequence;
	w.max_ticks = max_ticks;

	stop = tempo_run(&w);
	*count = w.n;

	if (stop == TEMPO_STOP_OOM) {
		tempo_free(&w);
		return -XMP_ERROR_SYSTEM;
	}
	if (stop == TEMPO_STOP_BAD) {
		tempo_free(&w);
		return -XMP_ERROR_INVALID;
	}

	if (table != NULL) {
		if (capacity < w.n) {
			/* Capacity shortage: leave the caller's table untouched
			 * and report the required entry count via *count. */
			tempo_free(&w);
			return -XMP_ERROR_INVALID;
		}
		memcpy(table, w.items, (size_t)w.n * sizeof(*table));
	}

	tempo_free(&w);

	if (stop == TEMPO_STOP_LIMIT)
		return -XMP_ERROR_TICK_LIMIT;

	/* TEMPO_STOP_LOOP and TEMPO_STOP_END are the two expected sequence
	 * boundaries; the table is complete in both cases. */
	return ret;
}
