#include "qoa_player.h"

/* The QOA implementation is provided by the linking translation unit
 * (api_probe.c / the regression test define QOA_IMPLEMENTATION). */
#include "qoa.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* 96000 ticks per second. One source sample spans 4/3/2 ticks at
 * 24/32/48 kHz. The device consumes ticks at even values (48 kHz). */
#define PLAYER_TICK_RATE 96000u
#define PLAYER_MAX_QUEUE 2

typedef struct {
	short pcm[QOA_FRAME_LEN * QOA_MAX_CHANNELS];
	unsigned int samplerate;
	unsigned int channels;
	unsigned int samples;      /* samples per channel in this frame */
	unsigned int tick_step;    /* ticks per source sample: 4, 3 or 2 */
} player_frame;

struct qoa_player {
	player_frame queue[PLAYER_MAX_QUEUE];
	unsigned int head;         /* oldest queued frame */
	unsigned int count;        /* queued frames, including the active one */
	uint64_t tick;             /* next even device tick to emit */
	uint64_t frame_tick;       /* global tick at which queue[head] starts */
	int finished;
};

qoa_player *qoa_player_create(void) {
	qoa_player *p = (qoa_player *)calloc(1, sizeof(qoa_player));
	return p;
}

void qoa_player_destroy(qoa_player *player) {
	free(player);
}

static int supported_format(unsigned int samplerate, unsigned int channels) {
	return
		(samplerate == 24000u || samplerate == 32000u || samplerate == 48000u) &&
		(channels == 1u || channels == 2u);
}

int qoa_player_feed(qoa_player *player, const unsigned char *data, size_t size) {
	if (!player || !data || player->finished) {
		return -1;
	}
	if (size < 8 || size > 0xffffu) {
		return -1;
	}

	/* Parse the frame header ourselves; every frame gets a fresh qoa_desc so
	 * a frame's rate/channel state can never contaminate the next one. */
	unsigned int channels   = (unsigned int)data[0];
	unsigned int samplerate = ((unsigned int)data[1] << 16) |
	                          ((unsigned int)data[2] << 8)  |
	                          ((unsigned int)data[3]);
	unsigned int samples    = ((unsigned int)data[4] << 8) |
	                          ((unsigned int)data[5]);
	unsigned int frame_size = ((unsigned int)data[6] << 8) |
	                          ((unsigned int)data[7]);

	/* Validate before applying backpressure: a malformed frame stays invalid
	 * no matter how much room the queue has. */
	if (!supported_format(samplerate, channels) || samples == 0 ||
		samples > QOA_FRAME_LEN || frame_size != (unsigned int)size) {
		return -1;
	}
	if (player->count >= PLAYER_MAX_QUEUE) {
		return 1; /* backpressure: no state changes */
	}

	qoa_desc desc;
	memset(&desc, 0, sizeof(desc));
	desc.channels = channels;
	desc.samplerate = samplerate;

	player_frame *slot = &player->queue[(player->head + player->count) % PLAYER_MAX_QUEUE];
	unsigned int decoded = 0;
	unsigned int got = qoa_decode_frame(data, (unsigned int)size, &desc, slot->pcm, &decoded);
	if (got != (unsigned int)size || decoded != samples ||
		desc.channels != channels || desc.samplerate != samplerate) {
		return -1;
	}

	slot->samplerate = samplerate;
	slot->channels = channels;
	slot->samples = samples;
	slot->tick_step = PLAYER_TICK_RATE / samplerate;
	player->count++;
	return 0;
}

void qoa_player_finish(qoa_player *player) {
	if (player) {
		player->finished = 1;
	}
}

static short interp(int lo, int hi, uint64_t frac, uint64_t step) {
	/* Linear interpolation with a single truncation at the end, so negative
	 * slopes round exactly like the reference (lo*(step-frac)+hi*frac)/step. */
	long long v = ((long long)lo * (long long)(step - frac) +
	               (long long)hi * (long long)frac) / (long long)step;
	return (short)v;
}

/* Render one device tick attributed to active frame f, whose global start
 * tick is `start`. Returns 1 with a stereo pair on success, or 0 when the
 * interpolation right neighbour lives in the not-yet-received next frame:
 * the caller must stop at this tick and retry once more data is fed. */
static int render_tick(const player_frame *f, uint64_t start,
                       uint64_t tick, const player_frame *next,
                       int have_next, int finished,
                       short *out_left, short *out_right) {
	uint64_t step = f->tick_step;
	uint64_t rel = tick - start;
	uint64_t index = rel / step;
	uint64_t frac = rel % step;
	unsigned int ch = f->channels;

	short left, right;

	if (frac == 0) {
		/* Exact source sample position. */
		left = f->pcm[index * ch];
		right = (ch == 2) ? f->pcm[index * 2 + 1] : left;
	} else if (index + 1 < f->samples) {
		/* Ordinary interpolation inside the frame. */
		left = interp(f->pcm[index * ch], f->pcm[(index + 1) * ch], frac, step);
		if (ch == 2) {
			right = interp(f->pcm[index * 2 + 1], f->pcm[(index + 1) * 2 + 1], frac, step);
		} else {
			right = left; /* mono duplicated to both channels */
		}
	} else {
		/* Past the last source sample: the right neighbour is the next
		 * frame's first sample. Only borrow it for identical parameters;
		 * otherwise hold this frame's final sample. */
		int borrow = have_next && next->samplerate == f->samplerate &&
		             next->channels == f->channels;
		if (!borrow) {
			if (!finished && !have_next) {
				return 0; /* stop here, retry when the next frame arrives */
			}
			left = f->pcm[(f->samples - 1) * ch];
			right = (ch == 2) ? f->pcm[(f->samples - 1) * 2 + 1] : left;
		} else {
			left = interp(f->pcm[(f->samples - 1) * ch], next->pcm[0], frac, step);
			if (ch == 2) {
				right = interp(f->pcm[(f->samples - 1) * 2 + 1], next->pcm[1], frac, step);
			} else {
				right = left;
			}
		}
	}

	*out_left = left;
	*out_right = right;
	return 1;
}

size_t qoa_player_read(qoa_player *player, short *out, size_t capacity_frames) {
	if (!player || !out || capacity_frames == 0) {
		return 0;
	}

	size_t written = 0;
	while (written < capacity_frames) {
		if (player->count == 0) {
			break; /* nothing queued; finished or waiting for the next frame */
		}

		player_frame *f = &player->queue[player->head];
		uint64_t frame_end = player->frame_tick +
		                     (uint64_t)f->samples * f->tick_step;

		/* Frames are packed end-to-start; a tick at/after the active frame's
		 * end belongs to the next frame. Without it we block (unless finish
		 * confirms no more input, in which case the stream simply ends). */
		if (player->tick >= frame_end) {
			if (player->count < 2) {
				if (player->finished) {
					break;
				}
				return written; /* time does not advance */
			}
			player->head = (player->head + 1) % PLAYER_MAX_QUEUE;
			player->count--;
			player->frame_tick = frame_end;
			continue;
		}

		player_frame *next = &player->queue[(player->head + 1) % PLAYER_MAX_QUEUE];
		short left, right;
		if (!render_tick(f, player->frame_tick, player->tick, next,
		                 player->count >= 2, player->finished, &left, &right)) {
			return written; /* blocked on a missing next frame */
		}

		out[written * 2]     = left;
		out[written * 2 + 1] = right;
		written++;
		player->tick += 2; /* global even-tick device grid */

		/* Release the active frame as soon as its last owned tick has been
		 * emitted so a blocked producer can enqueue the next frame at once.
		 * Any interpolation that needed that next frame has already happened
		 * above (or was held back until it arrives). */
		frame_end = player->frame_tick +
		            (uint64_t)f->samples * f->tick_step;
		if (player->tick >= frame_end) {
			player->head = (player->head + 1) % PLAYER_MAX_QUEUE;
			player->count--;
			player->frame_tick = frame_end;
		}
	}

	return written;
}
