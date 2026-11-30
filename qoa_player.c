/*
	QOA streaming player.

	Consumes complete, self-contained QOA frames (frame header first, no
	"qoaf" file header) and renders them on a fixed 96000 ticks/second grid
	as interleaved stereo PCM for a 48 kHz output device.

	SPDX-License-Identifier: MIT
*/

#include "qoa_player.h"

/* Embed a private copy of the QOA decoder. Renaming the non-static entry
	points keeps qoa_player linkable next to a translation unit that also
	embeds qoa.h with QOA_IMPLEMENTATION (the original memory/file codec
	interface stays available from that translation unit). */
#define qoa_encode_header      qoa_player_priv_encode_header
#define qoa_encode_frame       qoa_player_priv_encode_frame
#define qoa_encode             qoa_player_priv_encode
#define qoa_max_frame_size     qoa_player_priv_max_frame_size
#define qoa_decode_header      qoa_player_priv_decode_header
#define qoa_decode_frame       qoa_player_priv_decode_frame
#define qoa_decode             qoa_player_priv_decode
#define qoa_write              qoa_player_priv_write
#define qoa_read               qoa_player_priv_read

#define QOA_IMPLEMENTATION
#include "qoa.h"

#include <stdlib.h>
#include <string.h>

#define QOA_PLAYER_TICKS_PER_SECOND 96000u
#define QOA_PLAYER_MAX_SAMPLES (QOA_SLICES_PER_FRAME * QOA_SLICE_LEN)
#define QOA_PLAYER_MAX_QUEUED 2

typedef struct {
	unsigned long long start;    /* global tick of this frame's first sample */
	unsigned long long duration; /* samples * ticks per sample */
	unsigned samples;
	unsigned channels;
	unsigned samplerate;
	int16_t pcm[QOA_PLAYER_MAX_SAMPLES * 2];
} qoa_player_frame;

struct qoa_player {
	qoa_player_frame frames[QOA_PLAYER_MAX_QUEUED];
	size_t count;
	int finished;
	unsigned long long next_tick; /* next global even tick to deliver */
	unsigned long long last_end;  /* end tick of the last frame seen */
	int16_t scratch[QOA_PLAYER_MAX_SAMPLES * 2];
};

static unsigned long long qoa_player_frame_duration(unsigned samples, unsigned samplerate) {
	return (unsigned long long)samples * (QOA_PLAYER_TICKS_PER_SECOND / samplerate);
}

static void qoa_player_erase_head(qoa_player *player) {
	player->last_end = player->frames[0].start + player->frames[0].duration;
	player->count--;
	if (player->count > 0) {
		player->frames[0] = player->frames[1];
	}
}

qoa_player *qoa_player_create(void) {
	return (qoa_player *)calloc(1, sizeof(qoa_player));
}

void qoa_player_destroy(qoa_player *player) {
	free(player);
}

int qoa_player_feed(qoa_player *player, const unsigned char *bytes, size_t size) {
	unsigned channels;
	unsigned samplerate;
	unsigned samples;
	unsigned frame_size;
	qoa_desc desc;
	unsigned frame_len = 0;
	unsigned used;
	qoa_player_frame *slot;

	if (!player || player->finished) {
		return -1;
	}
	if (!bytes || size < 8) {
		return -1;
	}

	/* Peek at the frame header so the decoder starts from this frame's own
		parameters. Nothing is cached between frames: an earlier frame's
		samplerate or channel count can never leak into this one. */
	channels   = bytes[0];
	samplerate = ((unsigned)bytes[1] << 16) | ((unsigned)bytes[2] << 8) | bytes[3];
	samples    = ((unsigned)bytes[4] << 8) | bytes[5];
	frame_size = ((unsigned)bytes[6] << 8) | bytes[7];

	if (channels < 1 || channels > 2) {
		return -1;
	}
	if (samplerate != 24000 && samplerate != 32000 && samplerate != 48000) {
		return -1;
	}
	if (samples == 0 || samples > QOA_PLAYER_MAX_SAMPLES) {
		return -1;
	}
	/* qoa_player_feed takes exactly one complete frame. */
	if ((size_t)frame_size != size) {
		return -1;
	}

	memset(&desc, 0, sizeof(desc));
	desc.channels = channels;
	desc.samplerate = samplerate;

	used = qoa_decode_frame(bytes, (unsigned)size, &desc, player->scratch, &frame_len);
	if (used != size || frame_len != samples) {
		return -1;
	}

	if (player->count >= QOA_PLAYER_MAX_QUEUED) {
		return 1;
	}

	slot = &player->frames[player->count];
	slot->start = (player->count > 0)
		? player->frames[player->count - 1].start + player->frames[player->count - 1].duration
		: player->last_end;
	slot->duration = qoa_player_frame_duration(samples, samplerate);
	slot->samples = samples;
	slot->channels = channels;
	slot->samplerate = samplerate;
	memcpy(slot->pcm, player->scratch, (size_t)samples * channels * sizeof(int16_t));
	player->count++;

	return 0;
}

size_t qoa_player_read(qoa_player *player, int16_t *out, size_t capacity_frames) {
	size_t written = 0;

	if (!player || !out) {
		return 0;
	}

	while (written < capacity_frames) {
		qoa_player_frame *frame;
		unsigned long long end;
		unsigned long long local;
		unsigned tps;
		unsigned index;
		unsigned frac;
		int a0, a1, b0, b1, o0, o1;

		if (player->count == 0) {
			break;
		}

		frame = &player->frames[0];
		end = frame->start + frame->duration;
		if (player->next_tick >= end) {
			qoa_player_erase_head(player);
			continue;
		}

		tps = QOA_PLAYER_TICKS_PER_SECOND / frame->samplerate;
		local = player->next_tick - frame->start;
		index = (unsigned)(local / tps);
		frac = (unsigned)(local % tps);
		if (index >= frame->samples) {
			break;
		}

		a0 = frame->pcm[index * frame->channels];
		a1 = frame->channels == 2 ? frame->pcm[index * 2 + 1] : a0;
		o0 = a0;
		o1 = a1;

		if (frac != 0) {
			if (index + 1 < frame->samples) {
				b0 = frame->pcm[(index + 1) * frame->channels];
				b1 = frame->channels == 2 ? frame->pcm[(index + 1) * 2 + 1] : b0;
			}
			else if (player->count >= 2) {
				qoa_player_frame *next = &player->frames[1];
				if (next->channels == frame->channels && next->samplerate == frame->samplerate) {
					/* Same grid: the next frame's first sample is the right
						neighbour of this last sample. */
					b0 = next->pcm[0];
					b1 = next->channels == 2 ? next->pcm[1] : b0;
				}
				else {
					/* The format changes; the old frame keeps its last sample
						for each of its remaining ticks. */
					b0 = a0;
					b1 = a1;
				}
			}
			else if (player->finished) {
				/* No further frame will come: hold the last sample. */
				b0 = a0;
				b1 = a1;
			}
			else {
				/* Interpolation needs the next frame, which has not arrived.
					Stop at this tick so playback resumes here once it does. */
				break;
			}

			/* Interpolate in full precision, truncating only the final
				value to an integer. */
			o0 = (int)(((long long)a0 * (long long)(tps - frac) +
				(long long)b0 * (long long)frac) / (long long)tps);
			o1 = (int)(((long long)a1 * (long long)(tps - frac) +
				(long long)b1 * (long long)frac) / (long long)tps);
		}

		out[written * 2] = (int16_t)o0;
		out[written * 2 + 1] = (int16_t)o1;
		written++;
		player->next_tick += 2;

		if (player->next_tick >= end) {
			qoa_player_erase_head(player);
		}
	}

	return written;
}

void qoa_player_finish(qoa_player *player) {
	if (player) {
		player->finished = 1;
	}
}
