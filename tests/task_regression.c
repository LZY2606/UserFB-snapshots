#define QOA_IMPLEMENTATION
#include "qoa.h"
#include "qoa_player.h"
#include "task_support/check.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Frame construction: real qoa_encode_frame output, decoded back with */
/* qoa_decode_frame into an independent reference PCM buffer.          */
/* ------------------------------------------------------------------ */

#define TEST_MAX_FRAMES 8
#define TEST_FRAME_BYTES QOA_FRAME_SIZE(QOA_MAX_CHANNELS, QOA_SLICES_PER_FRAME)

struct ref_frame {
	unsigned char bytes[TEST_FRAME_BYTES];
	unsigned int size;
	short pcm[QOA_FRAME_LEN * 2];
	unsigned int samplerate;
	unsigned int channels;
	unsigned int samples;
	unsigned int step; /* ticks per source sample */
};

static short gen_sample(unsigned int frame, unsigned int index, unsigned int channel) {
	int v = (int)(frame * 1733u + index * 211u + channel * 9173u) % 21001;
	return (short)(v - 10500);
}

static void init_lms(qoa_desc *desc) {
	for (unsigned int c = 0; c < desc->channels; c++) {
		desc->lms[c].weights[0] = 0;
		desc->lms[c].weights[1] = 0;
		desc->lms[c].weights[2] = -(1 << 13);
		desc->lms[c].weights[3] = (1 << 14);
		for (int i = 0; i < QOA_LMS_LEN; i++) {
			desc->lms[c].history[i] = 0;
		}
	}
}

static int build_frame(struct ref_frame *f, unsigned int rate,
                       unsigned int channels, unsigned int samples,
                       unsigned int seed) {
	short input[QOA_FRAME_LEN * 2];
	for (unsigned int i = 0; i < samples; i++) {
		for (unsigned int c = 0; c < channels; c++) {
			input[i * channels + c] = gen_sample(seed, i, c);
		}
	}

	qoa_desc enc;
	memset(&enc, 0, sizeof(enc));
	enc.samplerate = rate;
	enc.channels = channels;
	init_lms(&enc);

	unsigned int size = qoa_encode_frame(input, &enc, samples, f->bytes);
	if (!size) {
		return 1;
	}
	f->size = size;

	qoa_desc dec;
	memset(&dec, 0, sizeof(dec));
	dec.samplerate = rate;
	dec.channels = channels;

	unsigned int got = 0;
	unsigned int used = qoa_decode_frame(f->bytes, size, &dec, f->pcm, &got);
	if (used != size || got != samples ||
	    dec.samplerate != rate || dec.channels != channels) {
		return 1;
	}

	f->samplerate = rate;
	f->channels = channels;
	f->samples = samples;
	f->step = 96000u / rate;
	return 0;
}

/* Independent reference grid: walk every even tick in [0, total_end) and
 * attribute it to the frame whose tick range contains it, mirroring the
 * specification without sharing any player code. */
static short ref_interp(int lo, int hi, unsigned int frac, unsigned int step) {
	long long v = ((long long)lo * (step - frac) + (long long)hi * frac) / step;
	return (short)v;
}

static int reference_render(const struct ref_frame *frames, unsigned int nframes,
                            short **out_buf, size_t *out_count) {
	long long starts[TEST_MAX_FRAMES];
	long long acc = 0;
	for (unsigned int i = 0; i < nframes; i++) {
		starts[i] = acc;
		acc += (long long)frames[i].samples * frames[i].step;
	}
	size_t count = (size_t)((acc + 1) / 2); /* even ticks in [0, acc) */
	short *buf = (short *)malloc(count * 2 * sizeof(short));
	if (!buf) {
		return 1;
	}

	size_t w = 0;
	for (long long tick = 0; tick < acc; tick += 2) {
		unsigned int fi = 0;
		while (fi + 1 < nframes &&
		       tick >= starts[fi] + (long long)frames[fi].samples * frames[fi].step) {
			fi++;
		}
		const struct ref_frame *f = &frames[fi];
		long long rel = tick - starts[fi];
		unsigned int index = (unsigned int)(rel / f->step);
		unsigned int frac = (unsigned int)(rel % f->step);

		short left, right;
		if (frac == 0) {
			left = f->pcm[index * f->channels];
			right = (f->channels == 2) ? f->pcm[index * 2 + 1] : left;
		} else if (index + 1 < f->samples) {
			left = ref_interp(f->pcm[index * f->channels],
			                  f->pcm[(index + 1) * f->channels], frac, f->step);
			if (f->channels == 2) {
				right = ref_interp(f->pcm[index * 2 + 1],
				                   f->pcm[(index + 1) * 2 + 1], frac, f->step);
			} else {
				right = left;
			}
		} else {
			const struct ref_frame *next =
				(fi + 1 < nframes) ? &frames[fi + 1] : NULL;
			int borrow = next && next->samplerate == f->samplerate &&
			             next->channels == f->channels;
			if (borrow) {
				left = ref_interp(f->pcm[(f->samples - 1) * f->channels],
				                  next->pcm[0], frac, f->step);
				if (f->channels == 2) {
					right = ref_interp(f->pcm[(f->samples - 1) * 2 + 1],
					                   next->pcm[1], frac, f->step);
				} else {
					right = left;
				}
			} else {
				left = f->pcm[(f->samples - 1) * f->channels];
				right = (f->channels == 2)
					? f->pcm[(f->samples - 1) * 2 + 1]
					: left;
			}
		}
		buf[w * 2] = left;
		buf[w * 2 + 1] = right;
		w++;
	}

	if (w != count) {
		free(buf);
		return 1;
	}
	*out_buf = buf;
	*out_count = count;
	return 0;
}

/* Pump frames through the player with varying request sizes and feed/read
 * ordering, finish the stream, and compare the complete output with the
 * independent reference. */
static int pump_and_compare(const struct ref_frame *frames, unsigned int nframes,
                            const unsigned int *caps, unsigned int ncaps,
                            int empty_read_first) {
	qoa_player *p = qoa_player_create();
	if (!p) {
		return 1;
	}

	short *ref = NULL;
	size_t ref_count = 0;
	if (reference_render(frames, nframes, &ref, &ref_count)) {
		qoa_player_destroy(p);
		return 1;
	}

	short *got = (short *)malloc((ref_count + 1) * 2 * sizeof(short));
	if (!got) {
		free(ref);
		qoa_player_destroy(p);
		return 1;
	}

	if (empty_read_first) {
		if (qoa_player_read(p, got, 7) != 0) {
			goto fail;
		}
	}

	unsigned int fed = 0;
	size_t total = 0;
	unsigned int cap_index = 0;
	int finished = 0;
	for (;;) {
		while (fed < nframes) {
			int rc = qoa_player_feed(p, frames[fed].bytes, frames[fed].size);
			if (rc == 1) {
				break; /* backpressure: drain some audio first */
			}
			if (rc != 0) {
				goto fail;
			}
			fed++;
		}

		size_t cap = caps[cap_index++ % ncaps];
		size_t n = qoa_player_read(p, got + total * 2, cap);
		if (n > cap || total + n > ref_count) {
			goto fail;
		}
		total += n;

		if (fed == nframes) {
			if (!finished) {
				qoa_player_finish(p);
				qoa_player_finish(p); /* repeatable */
				finished = 1;
			}
			if (n == 0) {
				break;
			}
		}
	}

	if (total != ref_count ||
	    memcmp(got, ref, ref_count * 2 * sizeof(short)) != 0) {
		goto fail;
	}

	free(got);
	free(ref);
	qoa_player_destroy(p);
	return 0;

fail:
	free(got);
	free(ref);
	qoa_player_destroy(p);
	return 1;
}

/* ------------------------------------------------------------------ */
/* Cases                                                              */
/* ------------------------------------------------------------------ */

static int case_mono_24k_grid(void) {
	struct ref_frame frames[5];
	static const unsigned int lens[] = {7, 20, 23, 1, 40};
	for (unsigned int i = 0; i < 5; i++) {
		if (build_frame(&frames[i], 24000, 1, lens[i], i)) {
			return 1;
		}
	}

	/* Same-rate frames borrow the next frame's first sample at the boundary,
	 * and mono must be duplicated on both channels. */
	const unsigned int caps_a[] = {1, 3, 7, 16};
	if (pump_and_compare(frames, 5, caps_a, 4, 0)) {
		return 1;
	}
	const unsigned int caps_b[] = {2, 5, 13};
	if (pump_and_compare(frames, 5, caps_b, 3, 1)) {
		return 1;
	}

	short *ref = NULL;
	size_t ref_count = 0;
	if (reference_render(frames, 5, &ref, &ref_count)) {
		return 1;
	}
	for (size_t i = 0; i < ref_count; i++) {
		TASK_CHECK(ref[2 * i] == ref[2 * i + 1]);
	}
	free(ref);
	return 0;
}

static int case_stereo_48k_passthrough(void) {
	struct ref_frame frames[3];
	static const unsigned int lens[] = {20, 25, 3};
	for (unsigned int i = 0; i < 3; i++) {
		if (build_frame(&frames[i], 48000, 2, lens[i], i + 10)) {
			return 1;
		}
	}

	const unsigned int caps[] = {1, 2, 8, 31};
	if (pump_and_compare(frames, 3, caps, 4, 0)) {
		return 1;
	}

	/* At 48 kHz the even-tick grid lands exactly on every source sample. */
	short *ref = NULL;
	size_t ref_count = 0;
	if (reference_render(frames, 3, &ref, &ref_count)) {
		return 1;
	}
	size_t offset = 0;
	for (unsigned int fi = 0; fi < 3; fi++) {
		for (unsigned int i = 0; i < frames[fi].samples; i++) {
			TASK_CHECK(ref[(offset + i) * 2] == frames[fi].pcm[i * 2]);
			TASK_CHECK(ref[(offset + i) * 2 + 1] == frames[fi].pcm[i * 2 + 1]);
		}
		offset += frames[fi].samples;
	}
	TASK_CHECK(offset == ref_count);
	free(ref);
	return 0;
}

static int case_format_change_holds_boundary(void) {
	/* 32 kHz with an odd sample count ends on an odd tick; the following
	 * 48 kHz stereo frame must continue the global even-tick grid, and the
	 * boundary ticks hold the old frame's final sample (no borrowing across
	 * different parameters). */
	struct ref_frame frames[2];
	if (build_frame(&frames[0], 32000, 2, 21, 20)) {
		return 1;
	}
	if (build_frame(&frames[1], 48000, 2, 10, 21)) {
		return 1;
	}
	TASK_CHECK(frames[0].samples * frames[0].step == 63u);

	const unsigned int caps[] = {1, 4, 9};
	if (pump_and_compare(frames, 2, caps, 3, 1)) {
		return 1;
	}

	short *ref = NULL;
	size_t ref_count = 0;
	if (reference_render(frames, 2, &ref, &ref_count)) {
		return 1;
	}
	/* Tick 62 is the last even tick inside the 32k frame: held last sample. */
	TASK_CHECK(ref[31 * 2] == frames[0].pcm[20 * 2]);
	TASK_CHECK(ref[31 * 2 + 1] == frames[0].pcm[20 * 2 + 1]);
	/* Tick 64 is inside the 48k frame (rel=1, half-way between samples 0,1). */
	short expect_l = ref_interp(frames[1].pcm[0], frames[1].pcm[2], 1, 2);
	short expect_r = ref_interp(frames[1].pcm[1], frames[1].pcm[3], 1, 2);
	TASK_CHECK(ref[32 * 2] == expect_l);
	TASK_CHECK(ref[32 * 2 + 1] == expect_r);
	free(ref);
	return 0;
}

static int case_rate_and_channel_chain(void) {
	struct ref_frame frames[4];
	if (build_frame(&frames[0], 24000, 1, 13, 30)) {
		return 1;
	}
	if (build_frame(&frames[1], 32000, 1, 17, 31)) {
		return 1;
	}
	if (build_frame(&frames[2], 48000, 2, 19, 32)) {
		return 1;
	}
	if (build_frame(&frames[3], 24000, 2, 11, 33)) {
		return 1;
	}
	const unsigned int caps_a[] = {1, 1, 2, 6};
	TASK_CHECK(pump_and_compare(frames, 4, caps_a, 4, 0) == 0);
	const unsigned int caps_b[] = {3, 10, 1};
	TASK_CHECK(pump_and_compare(frames, 4, caps_b, 3, 1) == 0);

	/* The 32k middle frame has an odd length (17*3 = 51 ticks), so frame
	 * boundaries land on odd ticks; verify the chain keeps the global
	 * even-tick phase across all of them. */
	long long at = 0;
	for (unsigned int fi = 0; fi < 4; fi++) {
		at += (long long)frames[fi].samples * frames[fi].step;
	}
	TASK_CHECK(at == 185);
	return 0;
}

static int case_backpressure_retry(void) {
	struct ref_frame frames[4];
	for (unsigned int i = 0; i < 4; i++) {
		if (build_frame(&frames[i], 32000, 2, 20 + i * 7, 40 + i)) {
			return 1;
		}
	}

	qoa_player *p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, frames[0].bytes, frames[0].size) == 0);
	TASK_CHECK(qoa_player_feed(p, frames[1].bytes, frames[1].size) == 0);
	/* Queue holds at most two frames; further feeds are backpressure. */
	TASK_CHECK(qoa_player_feed(p, frames[2].bytes, frames[2].size) == 1);
	TASK_CHECK(qoa_player_feed(p, frames[3].bytes, frames[3].size) == 1);

	short *ref = NULL;
	size_t ref_count = 0;
	TASK_CHECK(reference_render(frames, 4, &ref, &ref_count) == 0);
	short *all = (short *)malloc((ref_count + 1) * 2 * sizeof(short));
	TASK_CHECK(all != NULL);
	size_t total = 0;

	/* Frame 0 spans 20*3 = 60 ticks = 30 device frames. Draining exactly
	 * that many pops it and frees one queue slot. */
	size_t got = qoa_player_read(p, all, 30);
	TASK_CHECK(got == 30);
	total += got;

	/* Retrying after making room succeeds and must not duplicate a frame. */
	TASK_CHECK(qoa_player_feed(p, frames[2].bytes, frames[2].size) == 0);
	TASK_CHECK(qoa_player_feed(p, frames[3].bytes, frames[3].size) == 1);

	/* Frame 1 spans 27*3 = 81 ticks: 41 even device ticks before its end. */
	got = qoa_player_read(p, all + total * 2, 41);
	TASK_CHECK(got == 41);
	total += got;
	TASK_CHECK(qoa_player_feed(p, frames[3].bytes, frames[3].size) == 0);

	qoa_player_finish(p);
	for (;;) {
		size_t n = qoa_player_read(p, all + total * 2, 5);
		total += n;
		TASK_CHECK(total <= ref_count);
		if (n == 0) {
			break;
		}
	}
	TASK_CHECK(total == ref_count);
	/* Exact match against the independent grid proves no frame was repeated
	 * or skipped while the queue was full. */
	TASK_CHECK(memcmp(all, ref, ref_count * 2 * sizeof(short)) == 0);
	TASK_CHECK(qoa_player_read(p, all, 4) == 0);

	free(all);
	free(ref);
	qoa_player_destroy(p);
	return 0;
}

static int case_eof_hold_and_stop(void) {
	struct ref_frame frames[2];
	if (build_frame(&frames[0], 24000, 1, 2, 50)) {
		return 1;
	}
	if (build_frame(&frames[1], 24000, 1, 1, 51)) {
		return 1;
	}

	qoa_player *p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, frames[0].bytes, frames[0].size) == 0);

	short out[16];
	TASK_CHECK(qoa_player_read(p, out, 16) == 3);
	/* Tick 6 needs the next frame's first sample and none is available. */
	TASK_CHECK(qoa_player_read(p, out, 16) == 0);
	TASK_CHECK(qoa_player_feed(p, frames[1].bytes, frames[1].size) == 0);
	/* Same parameters: interpolate across the boundary. */
	TASK_CHECK(qoa_player_read(p, out, 1) == 1);
	short cross = ref_interp(frames[0].pcm[1], frames[1].pcm[0], 2, 4);
	TASK_CHECK(out[0] == cross && out[1] == cross);

	qoa_player_finish(p);
	/* The last frame owns ticks 8..11; the even grid still takes tick 8 and
	 * tick 10, both holding its single sample, then the stream stops. */
	size_t n = qoa_player_read(p, out, 16);
	TASK_CHECK(n == 2);
	TASK_CHECK(out[0] == frames[1].pcm[0] && out[1] == frames[1].pcm[0]);
	TASK_CHECK(out[2] == frames[1].pcm[0] && out[3] == frames[1].pcm[0]);
	TASK_CHECK(qoa_player_read(p, out, 16) == 0);
	/* Feeding after finish is rejected; finish stays repeatable. */
	TASK_CHECK(qoa_player_feed(p, frames[0].bytes, frames[0].size) == -1);
	qoa_player_finish(p);
	qoa_player_destroy(p);

	/* A finished, never-fed player immediately reports end-of-stream. */
	p = qoa_player_create();
	TASK_CHECK(p != NULL);
	qoa_player_finish(p);
	TASK_CHECK(qoa_player_read(p, out, 16) == 0);
	TASK_CHECK(qoa_player_feed(p, frames[0].bytes, frames[0].size) == -1);
	qoa_player_destroy(p);
	return 0;
}

static int case_invalid_frames_rejected(void) {
	struct ref_frame good;
	if (build_frame(&good, 24000, 1, 12, 60)) {
		return 1;
	}
	struct ref_frame tmp = good;

	qoa_player *p = qoa_player_create();
	TASK_CHECK(p != NULL);

	/* Unsupported samplerate. */
	tmp = good;
	tmp.bytes[1] = 0x00;
	tmp.bytes[2] = 0x56;
	tmp.bytes[3] = 0x22; /* 22050 Hz */
	TASK_CHECK(qoa_player_feed(p, tmp.bytes, tmp.size) == -1);

	/* Unsupported channel count. */
	tmp = good;
	tmp.bytes[0] = 3;
	TASK_CHECK(qoa_player_feed(p, tmp.bytes, tmp.size) == -1);

	/* Truncated frame: declared frame size no longer matches. */
	TASK_CHECK(qoa_player_feed(p, good.bytes, good.size - 1) == -1);

	/* Corrupted frame size field. */
	tmp = good;
	tmp.bytes[7] = (unsigned char)(tmp.bytes[7] ^ 0x01);
	TASK_CHECK(qoa_player_feed(p, tmp.bytes, tmp.size) == -1);

	/* NULL / zero-size inputs. */
	TASK_CHECK(qoa_player_feed(p, NULL, 8) == -1);
	TASK_CHECK(qoa_player_feed(p, good.bytes, 0) == -1);

	/* Rejections must not advance time: the valid frame still plays from
	 * tick zero. */
	TASK_CHECK(qoa_player_feed(p, good.bytes, good.size) == 0);
	short out[8];
	TASK_CHECK(qoa_player_read(p, out, 1) == 1);
	TASK_CHECK(out[0] == good.pcm[0] && out[1] == good.pcm[0]);

	qoa_player_destroy(p);
	return 0;
}

static int case_blocked_tick_resumes(void) {
	struct ref_frame frames[3];
	if (build_frame(&frames[0], 24000, 1, 2, 70)) {
		return 1;
	}
	if (build_frame(&frames[1], 48000, 2, 5, 71)) {
		return 1; /* different parameters: boundary holds instead */
	}
	if (build_frame(&frames[2], 48000, 2, 4, 72)) {
		return 1;
	}

	qoa_player *p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, frames[0].bytes, frames[0].size) == 0);

	short out[32];
	TASK_CHECK(qoa_player_read(p, out, 16) == 3);
	/* Blocked at tick 6 waiting for a frame that never arrives yet. */
	TASK_CHECK(qoa_player_read(p, out, 16) == 0);
	TASK_CHECK(qoa_player_feed(p, frames[1].bytes, frames[1].size) == 0);

	/* Different format: tick 6 holds the old frame's last sample, and the
	 * 48k frame starts at the odd tick 8 boundary with the global grid. */
	TASK_CHECK(qoa_player_read(p, out, 1) == 1);
	TASK_CHECK(out[0] == frames[0].pcm[1] && out[1] == frames[0].pcm[1]);

	/* Same-format second frame: its tail interpolation can borrow frame 2,
	 * otherwise it blocks until frame 2 is fed. */
	TASK_CHECK(qoa_player_feed(p, frames[2].bytes, frames[2].size) == 0);
	qoa_player_finish(p);

	short *ref = NULL;
	size_t ref_count = 0;
	TASK_CHECK(reference_render(frames, 3, &ref, &ref_count) == 0);
	size_t total = 4; /* 3 + 1 already read */
	for (;;) {
		size_t n = qoa_player_read(p, out, 3);
		for (size_t i = 0; i < n; i++) {
			TASK_CHECK(total + i < ref_count);
			TASK_CHECK(out[2 * i] == ref[(total + i) * 2]);
			TASK_CHECK(out[2 * i + 1] == ref[(total + i) * 2 + 1]);
		}
		total += n;
		if (n == 0) {
			break;
		}
	}
	TASK_CHECK(total == ref_count);

	free(ref);
	qoa_player_destroy(p);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Registry                                                           */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{"LiveRateGrid", "mono_24k_grid",              case_mono_24k_grid},
	{"LiveRateGrid", "stereo_48k_passthrough",     case_stereo_48k_passthrough},
	{"LiveRateGrid", "format_change_holds_boundary", case_format_change_holds_boundary},
	{"LiveRateGrid", "rate_and_channel_chain",     case_rate_and_channel_chain},
	{"LiveRateGrid", "backpressure_retry_no_dup",  case_backpressure_retry},
	{"LiveRateGrid", "eof_hold_and_stop",          case_eof_hold_and_stop},
	{"LiveRateGrid", "invalid_frames_rejected",    case_invalid_frames_rejected},
	{"LiveRateGrid", "blocked_tick_resumes",       case_blocked_tick_resumes},
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
