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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

/*
 * Frame-scheduled sample-accurate timed event player.
 *
 * This file implements the public xmp_start_timed_player /
 * xmp_schedule_event / xmp_play_timed_buffer / xmp_get_timed_position API.
 * It drives the unchanged libxmp song clock one natural tick at a time
 * (libxmp_player_tick) and renders each tick through the segmented mixer in
 * src/mixer.c, splitting the sample timeline at scheduled event positions
 * and at host read boundaries.  External events are applied at their exact
 * output frame: at a tick boundary the song tick update runs first, then the
 * due events in submission order, then the first sample of the new segment.
 *
 * The implementation is single-threaded and does not support concurrent or
 * reentrant use, matching the rest of libxmp.
 */

#include "common.h"
#include "player.h"
#include "mixer.h"
#include "virtual.h"
#include "timed.h"

#define TIMED_MAX_EVENTS	1024

struct timed_event {
	unsigned long long at;		/* output frame position */
	unsigned int seq;		/* submission order tie-break */
	int channel;			/* module channel (0..mod->chn-1) */
	struct xmp_event ev;		/* copied event */
};

struct timed_player {
	int active;
	int rate;
	int format;
	int out_chn;			/* output channels: 1 mono, 2 stereo */

	unsigned long long position;	/* delivered output frames */
	int ended;			/* song reported end */

	/* Current natural tick cursor in delivered-frame coordinates. */
	int tick_armed;
	unsigned long long tick_start;
	unsigned long long tick_end;

	/* Pending events kept sorted by (at, seq). */
	struct timed_event q[TIMED_MAX_EVENTS];
	int qcount;
	unsigned int seq_next;

	struct timed_mixer *mx;
};

void libxmp_timed_detach(struct context_data *ctx)
{
	struct timed_player *td;

	if (ctx == NULL)
		return;

	td = ctx->timed;
	if (td == NULL)
		return;

	libxmp_mixer_timed_free(td->mx);
	free(td);
	ctx->timed = NULL;
}

/* Validate the constrained external event set.  Returns 0 when accepted. */
static int timed_validate_event(struct context_data *ctx, int channel,
				const struct xmp_event *e)
{
	struct xmp_module *mod = &ctx->m.mod;

	if (e == NULL)
		return -XMP_ERROR_INVALID;

	/* Events only address module (root) channels, never virtual/smix
	 * channels. */
	if (channel < 0 || channel >= mod->chn)
		return -XMP_ERROR_INVALID;

	/* Internal flag and both effect groups must be empty. */
	if (e->_flag != 0)
		return -XMP_ERROR_INVALID;
	if (e->fxt != 0 || e->fxp != 0 || e->f2t != 0 || e->f2p != 0)
		return -XMP_ERROR_INVALID;

	if (e->note >= 1 && e->note <= 120) {
		/* Note-on: valid nonzero 1-based instrument, volume 0..65. */
		if (e->ins == 0 || e->ins > mod->ins)
			return -XMP_ERROR_INVALID;
		if (!IS_VALID_INSTRUMENT((int)e->ins - 1))
			return -XMP_ERROR_INVALID;
		if (e->vol > 65)
			return -XMP_ERROR_INVALID;
		return 0;
	}

	if (e->note == XMP_KEY_OFF || e->note == XMP_KEY_CUT) {
		/* Release/cut carry no instrument or volume. */
		if (e->ins != 0 || e->vol != 0)
			return -XMP_ERROR_INVALID;
		return 0;
	}

	/* XMP_KEY_FADE, note 0 and out-of-range notes are not accepted. */
	return -XMP_ERROR_INVALID;
}

int xmp_start_timed_player(xmp_context opaque, int rate, int format)
{
	struct context_data *ctx = (struct context_data *)opaque;
	struct timed_player *td;
	int rc;

	if (ctx == NULL)
		return -XMP_ERROR_INVALID;

	/* Rate and format conventions match xmp_start_player. */
	if (rate < XMP_MIN_SRATE || rate > XMP_MAX_SRATE)
		return -XMP_ERROR_INVALID;

	/* Only 16-bit signed mono (XMP_FORMAT_MONO) or stereo (format 0)
	 * ordinary C software mixing is supported. */
	if (format != 0 && format != XMP_FORMAT_MONO)
		return -XMP_ERROR_INVALID;

	if (ctx->state < XMP_STATE_LOADED)
		return -XMP_ERROR_STATE;

	/* Only XM (FT2 event reader) and IT modules are supported. */
	if (ctx->m.read_event_type != READ_EVENT_FT2 &&
	    ctx->m.read_event_type != READ_EVENT_IT)
		return -XMP_ERROR_FORMAT;

	/* Starting again on a context that already has a timed session goes
	 * through xmp_start_player(), which ends the old player and invokes
	 * libxmp_timed_detach() via xmp_end_player(), clearing the queue and
	 * resetting the position. */
	rc = xmp_start_player(opaque, rate, format);
	if (rc != 0)
		return rc;

	td = (struct timed_player *)calloc(1, sizeof(struct timed_player));
	if (td == NULL) {
		xmp_end_player(opaque);
		return -XMP_ERROR_SYSTEM;
	}

	td->active = 1;
	td->rate = rate;
	td->format = format;
	td->out_chn = (format & XMP_FORMAT_MONO) ? 1 : 2;
	td->position = 0;
	td->seq_next = 0;

	td->mx = libxmp_mixer_timed_new(ctx, td->out_chn);
	if (td->mx == NULL) {
		free(td);
		xmp_end_player(opaque);
		return -XMP_ERROR_SYSTEM;
	}

	ctx->timed = td;
	return 0;
}

int xmp_schedule_event(xmp_context opaque, unsigned long long at,
		       int channel, const struct xmp_event *event)
{
	struct context_data *ctx = (struct context_data *)opaque;
	struct timed_player *td;
	struct timed_event *te;
	int pos, i;

	if (ctx == NULL)
		return -XMP_ERROR_INVALID;

	td = ctx->timed;
	if (td == NULL || !td->active)
		return -XMP_ERROR_STATE;

	/* Validate everything before touching the queue so a rejection leaves
	 * the queue and the sound unchanged. */
	if (timed_validate_event(ctx, channel, event) != 0)
		return -XMP_ERROR_INVALID;

	if (at < td->position)
		return -XMP_ERROR_INVALID;

	if (td->qcount >= TIMED_MAX_EVENTS)
		return -XMP_ERROR_INVALID;

	/* Insert in ascending (at) order; equal timestamps keep submission
	 * order because the new entry is placed after all existing entries
	 * with the same at. */
	pos = td->qcount;
	for (i = 0; i < td->qcount; i++) {
		if (td->q[i].at > at) {
			pos = i;
			break;
		}
	}

	for (i = td->qcount; i > pos; i--)
		td->q[i] = td->q[i - 1];

	te = &td->q[pos];
	te->at = at;
	te->seq = td->seq_next++;
	te->channel = channel;
	memcpy(&te->ev, event, sizeof(struct xmp_event));
	td->qcount++;

	return 0;
}

int xmp_get_timed_position(xmp_context opaque, unsigned long long *position)
{
	struct context_data *ctx = (struct context_data *)opaque;
	struct timed_player *td;

	if (ctx == NULL || position == NULL)
		return -XMP_ERROR_INVALID;

	td = ctx->timed;
	if (td == NULL || !td->active)
		return -XMP_ERROR_STATE;

	/* Query only: never advances playback. */
	*position = td->position;
	return 0;
}

/* Apply one due external event using the original event/NNA/cut rules and
 * the segmented mixer's ramp/anti-click hooks. */
static void timed_apply_event(struct context_data *ctx, struct timed_player *td,
			     const struct timed_event *te)
{
	int chn = te->channel;
	const struct xmp_event *e = &te->ev;

	if (e->note >= 1 && e->note <= 120) {
		/* Full original note trigger: instrument/sample mapping, IT
		 * NNA and duplicate checks, envelope reset and channel
		 * migration all happen inside libxmp_read_event(). */
		libxmp_read_event(ctx, e, chn);

		/* Publish pitch/volume/pan immediately at envelope position
		 * 0 without rerunning the tick's slide/vibrato/counter
		 * updates. */
		libxmp_player_timed_publish(ctx, chn);

		/* Start the ticksize/8 onset ramp and phase continuity for
		 * the voice now mapped to the channel. */
		libxmp_mixer_timed_arm_onset(ctx, td->mx, chn);
	} else if (e->note == XMP_KEY_OFF) {
		/* Original key-off sets envelope release/fade flags (XM and
		 * IT paths); the sample sustain release is acted on now, while
		 * envelope release advancement and fadeout stay on the next
		 * natural tick. */
		libxmp_read_event(ctx, e, chn);
		libxmp_player_timed_keyoff(ctx, chn);
	} else {
		/* XMP_KEY_CUT: original channel reset with the preserved tail
		 * feeding the persistent anti-click decay. */
		int voc = libxmp_player_timed_cut(ctx, chn);
		libxmp_mixer_timed_cut(ctx, td->mx, voc);
	}
}

int xmp_play_timed_buffer(xmp_context opaque, void *out, int frames)
{
	struct context_data *ctx = (struct context_data *)opaque;
	struct timed_player *td;
	int16 *dst;
	int filled = 0;

	if (ctx == NULL)
		return -XMP_ERROR_INVALID;

	td = ctx->timed;
	if (td == NULL || !td->active)
		return -XMP_ERROR_STATE;

	if (frames < 0)
		return -XMP_ERROR_INVALID;

	/* frames == 0 is a legal no-op (notably out == NULL): return 0 and
	 * do not process events or advance the playback position. */
	if (frames == 0)
		return 0;

	if (out == NULL)
		return -XMP_ERROR_INVALID;

	/* Reject frame/channel conversion overflow. */
	if ((unsigned long long)frames * (unsigned)td->out_chn >
	    (unsigned long long)INT_MAX)
		return -XMP_ERROR_INVALID;

	dst = (int16 *)out;

	while (filled < frames) {
		long long seg;
		unsigned long long next_at;
		int i;

		if (td->ended)
			break;

		/* Arm the next natural tick: run the unchanged song clock
		 * update first (row read/effects/envelopes), then prepare the
		 * tick's mixer frame count and accumulator. */
		if (!td->tick_armed) {
			int rc = libxmp_player_tick(ctx);
			if (rc < 0) {
				td->ended = 1;
				break;
			}

			td->tick_start = td->position;
			libxmp_mixer_timed_begin_tick(ctx, td->mx);
			td->tick_end = td->position +
				       (unsigned long long)ctx->s.ticksize;
			td->tick_armed = 1;
		}

		/* Events exactly at the current position take effect before
		 * the first sample of this segment, in submission order. */
		while (td->qcount > 0 && td->q[0].at == td->position) {
			struct timed_event te = td->q[0];

			for (i = 0; i < td->qcount - 1; i++)
				td->q[i] = td->q[i + 1];
			td->qcount--;

			timed_apply_event(ctx, td, &te);
		}

		/* Defensive: an event whose timestamp slipped behind must not
		 * stall the loop; it should never occur given the segment
		 * caps below and the schedule-time position check. */
		if (td->qcount > 0 && td->q[0].at < td->position) {
			for (i = 0; i < td->qcount - 1; i++)
				td->q[i] = td->q[i + 1];
			td->qcount--;
			continue;
		}

		/* The next scheduled event bounds the continuous segment. */
		next_at = ~(unsigned long long)0;
		if (td->qcount > 0)
			next_at = td->q[0].at;

		seg = (long long)(frames - filled);

		if ((long long)(td->tick_end - td->position) < seg)
			seg = (long long)(td->tick_end - td->position);

		if (next_at != ~(unsigned long long)0 &&
		    (long long)(next_at - td->position) < seg)
			seg = (long long)(next_at - td->position);

		if (seg <= 0) {
			/* Reached a tick boundary; arm the next song tick on
			 * the following iteration so boundary events are
			 * processed after that tick update. */
			if (td->position >= td->tick_end)
				td->tick_armed = 0;
			continue;
		}

		/* Render the segment.  The mixer carries phase/ramps/decays
		 * across calls, so chunk size does not affect the PCM. */
		{
			int produced = libxmp_mixer_timed_render(
				ctx, td->mx, (int)seg, dst);
			if (produced <= 0)
				break;

			dst += (size_t)produced * (size_t)td->out_chn;
			td->position += (unsigned long long)produced;
			filled += produced;
		}

		if (td->position >= td->tick_end)
			td->tick_armed = 0;
	}

	return filled;
}
