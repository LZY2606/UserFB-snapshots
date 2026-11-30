/*
	LiveRateGrid regression tests.

	Frames are produced with the real qoa_encode_frame and decoded once with
	the original qoa_decode_frame. A separate playback-grid reference is then
	built from those decoded samples, and the streaming qoa_player is compared
	against it under different read sizes and feed/read orders.
*/

#define QOA_IMPLEMENTATION
#include "qoa.h"
#include "qoa_player.h"
#include "task_support/check.h"

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define TPS 96000u
#define MAX_FRAMES 8
#define MAX_SAMPLES 256
#define OUT_CAP 4096

typedef struct {
	unsigned char bytes[8 + 16 * 2 + 8 * 32 * 2 + 8];
	unsigned size;
	short pcm[MAX_SAMPLES * 2];
	unsigned samples;
	unsigned channels;
	unsigned rate;
} enc_frame;

/* Encode one short frame with the real encoder and decode it once with the
	real decoder; f->pcm becomes the reference PCM for the grid. */
static int make_frame(enc_frame *f, const short *pcm, unsigned rate, unsigned channels, unsigned samples) {
	qoa_desc enc;
	qoa_desc dec;
	unsigned frame_len = 0;
	unsigned used;

	memset(f, 0, sizeof(*f));
	memset(&enc, 0, sizeof(enc));
	enc.channels = channels;
	enc.samplerate = rate;
	enc.samples = samples;
	for (unsigned c = 0; c < channels; c++) {
		enc.lms[c].weights[2] = -(1 << 13);
		enc.lms[c].weights[3] =  (1 << 14);
	}

	f->size = qoa_encode_frame(pcm, &enc, samples, f->bytes);
	if (!f->size) {
		return 0;
	}
	f->samples = samples;
	f->channels = channels;
	f->rate = rate;

	memset(&dec, 0, sizeof(dec));
	dec.channels = channels;
	dec.samplerate = rate;
	used = qoa_decode_frame(f->bytes, f->size, &dec, f->pcm, &frame_len);
	return used == f->size && frame_len == samples;
}

static int interp(int a, int b, unsigned frac, unsigned tps) {
	long long v = (long long)a * (long long)(tps - frac) + (long long)b * (long long)frac;
	return (int)(v / (long long)tps);
}

/* Independent rendering of the 96000 ticks/second playback grid.

	Ticks are global and even; a tick belongs to the frame whose start is at
	or before it and whose end has not been reached. Non-sample ticks are
	linearly interpolated and truncated to an integer. Mono is duplicated.

	When `finished` is false, output stops at the last tick that does not yet
	need the frame after the last one. */
static size_t expected_stream(const enc_frame *f, size_t n, int finished, int16_t *out, size_t cap) {
	unsigned long long starts[MAX_FRAMES];
	unsigned long long total = 0;
	unsigned long long limit;
	size_t written = 0;

	for (size_t i = 0; i < n; i++) {
		starts[i] = total;
		total += (unsigned long long)f[i].samples * (TPS / f[i].rate);
	}

	if (n == 0) {
		return 0;
	}
	if (finished) {
		limit = total;
	}
	else {
		/* The last picture tick is the last sample itself; ticks after it
			need a successor that is not known yet. */
		limit = starts[n - 1] +
			(unsigned long long)(f[n - 1].samples - 1) * (TPS / f[n - 1].rate) + 1;
	}

	for (unsigned long long t = 0; t < limit && written < cap; t += 2) {
		size_t i = 0;
		unsigned tps, index, frac;
		unsigned long long local;
		int a0, a1, b0, b1;

		while (i + 1 < n && starts[i + 1] <= t) {
			i++;
		}
		tps = TPS / f[i].rate;
		local = t - starts[i];
		index = (unsigned)(local / tps);
		frac = (unsigned)(local % tps);

		a0 = f[i].pcm[index * f[i].channels];
		a1 = f[i].channels == 2 ? f[i].pcm[index * 2 + 1] : a0;
		b0 = a0;
		b1 = a1;

		if (frac != 0) {
			if (index + 1 < f[i].samples) {
				b0 = f[i].pcm[(index + 1) * f[i].channels];
				b1 = f[i].channels == 2 ? f[i].pcm[(index + 1) * 2 + 1] : b0;
			}
			else if (i + 1 < n &&
				f[i + 1].channels == f[i].channels &&
				f[i + 1].rate == f[i].rate) {
				b0 = f[i + 1].pcm[0];
				b1 = f[i + 1].channels == 2 ? f[i + 1].pcm[1] : b0;
			}
			/* Otherwise the frame keeps its own last sample. */
		}

		out[written * 2] = (int16_t)(frac ? interp(a0, b0, frac, tps) : a0);
		out[written * 2 + 1] = (int16_t)(frac ? interp(a1, b1, frac, tps) : a1);
		written++;
	}

	return written;
}

static size_t drain(qoa_player *p, int16_t *out, size_t start, size_t max, const size_t *caps, size_t ncaps) {
	size_t written = 0;
	size_t slot = 0;
	size_t r;

	while (written < max) {
		size_t cap = caps[slot++ % ncaps];
		if (cap > max - written) {
			cap = max - written;
		}
		r = qoa_player_read(p, out + (start + written) * 2, cap);
		if (r == 0) {
			break;
		}
		written += r;
	}
	return written;
}

static const size_t chunk_caps[] = {1, 2, 3, 5, 7, 11};

/* --------------------------- Cases --------------------------- */

static int case_three_rates_interleaved(void) {
	static const short mono_24[] = {1000, -2000, 3000, -4000, 2500};
	static const short st_32[] = {
		1700, 4000, 2900, -1900, -4700, 2500, 800, -600, 1200, 900,
		-3300, 2200, 400, -700
	};
	static const short st_48[] = {-9900, 6500, 4000, -3100, 723, 258};
	enc_frame f[3];
	int16_t got[OUT_CAP * 2];
	int16_t want[OUT_CAP * 2];
	size_t gotn = 0;
	size_t wantn;
	size_t fed_third = 0;
	size_t slot = 0;
	qoa_player *p;

	TASK_CHECK(make_frame(&f[0], mono_24, 24000, 1, 5));
	TASK_CHECK(make_frame(&f[1], st_32, 32000, 2, 7));
	TASK_CHECK(make_frame(&f[2], st_48, 48000, 2, 3));

	p = qoa_player_create();
	TASK_CHECK(p != NULL);

	TASK_CHECK(qoa_player_feed(p, f[0].bytes, f[0].size) == 0);
	TASK_CHECK(qoa_player_feed(p, f[1].bytes, f[1].size) == 0);
	/* Two frames are already pending; the third must not be accepted yet. */
	TASK_CHECK(qoa_player_feed(p, f[2].bytes, f[2].size) == 1);

	while (gotn < OUT_CAP) {
		size_t r = qoa_player_read(p, got + gotn * 2, chunk_caps[slot++ % 6]);
		if (r != 0) {
			gotn += r;
			continue;
		}
		if (!fed_third) {
			int fed = qoa_player_feed(p, f[2].bytes, f[2].size);
			if (fed == 1) {
				break;
			}
			TASK_CHECK(fed == 0);
			fed_third = 1;
			continue;
		}
		break;
	}
	TASK_CHECK(fed_third == 1);

	qoa_player_finish(p);
	qoa_player_finish(p);
	gotn += drain(p, got, gotn, OUT_CAP - gotn, chunk_caps, 6);

	wantn = expected_stream(f, 3, 1, want, OUT_CAP);
	TASK_CHECK(wantn == 24); /* 10 + 11 + 3 ticks: 32 kHz odd length shifts phase */
	TASK_CHECK(gotn == wantn);
	TASK_CHECK(memcmp(got, want, gotn * 2 * sizeof(int16_t)) == 0);
	TASK_CHECK(qoa_player_read(p, got, 8) == 0);
	TASK_CHECK(qoa_player_feed(p, f[0].bytes, f[0].size) == -1);

	qoa_player_destroy(p);
	return 0;
}

static int case_same_rate_cross_frame(void) {
	static const short st_a[] = {1300, -2400, 3600, -4800, 1100, 720, -900, 1500};
	static const short st_b[] = {5000, -5200, 6100, -7300, -1400, 280, 900, -310};
	enc_frame f[2];
	int16_t got[OUT_CAP * 2];
	int16_t want[OUT_CAP * 2];
	size_t gotn = 0;
	size_t wantn;
	size_t tps;
	size_t boundary;
	qoa_player *p;

	TASK_CHECK(make_frame(&f[0], st_a, 32000, 2, 4));
	TASK_CHECK(make_frame(&f[1], st_b, 32000, 2, 4));

	p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, f[0].bytes, f[0].size) == 0);

	/* Only the first frame is available. Its final interpolation tick needs
		the next frame, so reading must stop there. */
	gotn = drain(p, got, 0, OUT_CAP, chunk_caps, 6);
	TASK_CHECK(gotn == 5); /* ticks 0, 2, 4, 6, 8 */

	TASK_CHECK(qoa_player_feed(p, f[1].bytes, f[1].size) == 0);
	gotn += drain(p, got, gotn, OUT_CAP - gotn, chunk_caps, 6);
	TASK_CHECK(gotn == 11); /* ticks 0..20; tick 22 needs the absent successor */
	qoa_player_finish(p);
	gotn += drain(p, got, gotn, OUT_CAP - gotn, chunk_caps, 6);

	wantn = expected_stream(f, 2, 1, want, OUT_CAP);
	TASK_CHECK(wantn == 12); /* 4 samples + 4 samples, even ticks only */
	TASK_CHECK(gotn == wantn);
	TASK_CHECK(memcmp(got, want, gotn * 2 * sizeof(int16_t)) == 0);

	/* The tick just before the frame boundary blends the last sample of the
		first frame with the first sample of the second frame. */
	tps = TPS / 32000;
	boundary = (size_t)f[0].samples * tps;
	TASK_CHECK(got[(boundary - 2) / 2 * 2] ==
		interp(f[0].pcm[(f[0].samples - 1) * 2], f[1].pcm[0], 1, (unsigned)tps));
	TASK_CHECK(got[(boundary - 2) / 2 * 2 + 1] ==
		interp(f[0].pcm[(f[0].samples - 1) * 2 + 1], f[1].pcm[1], 1, (unsigned)tps));
	TASK_CHECK(got[boundary / 2 * 2] == f[1].pcm[0]);
	TASK_CHECK(got[boundary / 2 * 2 + 1] == f[1].pcm[1]);

	qoa_player_destroy(p);
	return 0;
}

static int case_format_change_holds(void) {
	static const short mono_24[] = {1000, -2000};
	static const short st_48[] = {-9900, 6500};
	enc_frame f[2];
	int16_t got[OUT_CAP * 2];
	int16_t want[OUT_CAP * 2];
	size_t gotn = 0;
	size_t wantn;
	qoa_player *p;

	TASK_CHECK(make_frame(&f[0], mono_24, 24000, 1, 2));
	TASK_CHECK(make_frame(&f[1], st_48, 48000, 2, 1));

	p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, f[0].bytes, f[0].size) == 0);

	/* Ticks 0, 2 and 4 are deliverable; tick 6 needs the successor. */
	gotn = drain(p, got, 0, OUT_CAP, chunk_caps, 6);
	TASK_CHECK(gotn == 3);

	TASK_CHECK(qoa_player_feed(p, f[1].bytes, f[1].size) == 0);
	qoa_player_finish(p);
	gotn += drain(p, got, gotn, OUT_CAP - gotn, chunk_caps, 6);

	wantn = expected_stream(f, 2, 1, want, OUT_CAP);
	TASK_CHECK(wantn == 5); /* 8 + 2 ticks */
	TASK_CHECK(gotn == wantn);
	TASK_CHECK(memcmp(got, want, gotn * 2 * sizeof(int16_t)) == 0);

	/* The format differs, so the old frame holds its last sample for the
		remaining tick instead of interpolating into the new format. */
	TASK_CHECK(got[3 * 2] == f[0].pcm[1]);
	TASK_CHECK(got[3 * 2 + 1] == f[0].pcm[1]); /* mono duplicated */
	TASK_CHECK(got[4 * 2] == f[1].pcm[0]);
	TASK_CHECK(got[4 * 2 + 1] == f[1].pcm[1]);

	qoa_player_destroy(p);
	return 0;
}

static int case_backpressure_retry_no_duplicates(void) {
	static const short a[] = {1000, -1000, 2000, -2000, 3000, -3000, 1500, -1500, 2500, -2500};
	static const short b[] = {-4100, 4200, -4300, 4400, -4500, 4600, -4700, 4800};
	static const short c[] = {
		1100, -1200, 1300, -1400, 1500, -1600, 1700, -1800, 1900, -2000, 2100, -2200
	};
	enc_frame f[3];
	int16_t got[OUT_CAP * 2];
	int16_t want[OUT_CAP * 2];
	size_t gotn = 0;
	size_t wantn;
	int attempts = 0;
	qoa_player *p;

	TASK_CHECK(make_frame(&f[0], a, 48000, 2, 5));
	TASK_CHECK(make_frame(&f[1], b, 48000, 2, 4));
	TASK_CHECK(make_frame(&f[2], c, 48000, 2, 6));

	p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_feed(p, f[0].bytes, f[0].size) == 0);
	TASK_CHECK(qoa_player_feed(p, f[1].bytes, f[1].size) == 0);
	TASK_CHECK(qoa_player_feed(p, f[2].bytes, f[2].size) == 1);

	/* Consume until the queue has room, retrying the third frame. A failed
		feed must not advance playback. */
	for (;;) {
		size_t before = gotn;
		size_t r = qoa_player_read(p, got + gotn * 2, 2);
		gotn += r;
		TASK_CHECK(gotn - before == r);
		attempts++;
		if (qoa_player_feed(p, f[2].bytes, f[2].size) == 0) {
			break;
		}
		TASK_CHECK(r != 0);
		TASK_CHECK(attempts < 64);
	}

	qoa_player_finish(p);
	gotn += drain(p, got, gotn, OUT_CAP - gotn, chunk_caps, 6);
	wantn = expected_stream(f, 3, 1, want, OUT_CAP);
	TASK_CHECK(gotn == wantn); /* no frame delivered twice */
	TASK_CHECK(memcmp(got, want, gotn * 2 * sizeof(int16_t)) == 0);

	qoa_player_destroy(p);
	return 0;
}

static int case_feed_validation_and_finish(void) {
	static const short st_48[] = {-9900, 6500, 4000, -3100};
	enc_frame f;
	unsigned char bad[sizeof(f.bytes)];
	qoa_player *p;

	TASK_CHECK(make_frame(&f, st_48, 48000, 2, 2));
	TASK_CHECK(f.size > 8 && f.size <= sizeof(f.bytes));

	p = qoa_player_create();
	TASK_CHECK(p != NULL);
	TASK_CHECK(qoa_player_read(p, f.pcm, 0) == 0);
	TASK_CHECK(qoa_player_feed(p, NULL, 0) == -1);
	TASK_CHECK(qoa_player_feed(p, f.bytes, f.size - 1) == -1);

	memset(bad, 0, sizeof(bad));
	TASK_CHECK(qoa_player_feed(p, bad, sizeof(bad)) == -1); /* channels 0 */

	memcpy(bad, f.bytes, f.size);
	bad[0] = 3; /* channels */
	TASK_CHECK(qoa_player_feed(p, bad, f.size) == -1);

	memcpy(bad, f.bytes, f.size);
	bad[1] = (unsigned char)((44100 >> 16) & 0xff);
	bad[2] = (unsigned char)((44100 >> 8) & 0xff);
	bad[3] = (unsigned char)(44100 & 0xff);
	TASK_CHECK(qoa_player_feed(p, bad, f.size) == -1);

	memcpy(bad, f.bytes, f.size);
	bad[4] = 0;
	bad[5] = 0; /* zero samples */
	TASK_CHECK(qoa_player_feed(p, bad, f.size) == -1);

	memcpy(bad, f.bytes, f.size);
	bad[4] = 0x14; /* 5121 samples, more than a frame may hold */
	bad[5] = 0x01;
	TASK_CHECK(qoa_player_feed(p, bad, f.size) == -1);

	/* The rejected frames left the player untouched. */
	TASK_CHECK(qoa_player_feed(p, f.bytes, f.size) == 0);
	qoa_player_finish(p);
	TASK_CHECK(qoa_player_feed(p, f.bytes, f.size) == -1);
	qoa_player_finish(p);
	TASK_CHECK(qoa_player_read(p, f.pcm, 8) >= 0);

	qoa_player_destroy(p);
	qoa_player_destroy(NULL);
	return 0;
}

static int case_feed_read_ordering(void) {
	/* A mono 24k / stereo 32k / stereo 48k / mono 24k stream whose odd
		frame lengths make the global even-tick phase matter. Feeding and
		reading in different orders must yield the same grid. */
	static const short s0[] = {1000, -2000, 3000};
	static const short s1[] = {1700, 4000, 2900, -1900, -4700, 2500, 800, -600, 1200, 900};
	static const short s2[] = {-9900, 6500, 4000, -3100, 723, 258};
	static const short s3[] = {500, -700};
	static const unsigned rates[] = {24000, 32000, 48000, 24000};
	static const unsigned chans[] = {1, 2, 2, 1};
	const short *pcm[] = {s0, s1, s2, s3};
	static const unsigned lens[] = {3, 5, 3, 2};
	static const size_t order_caps[][3] = {
		{1, 1, 1},
		{2, 3, 5},
		{7, 1, 4},
		{64, 64, 64},
		{3, 2, 1},
	};
	enc_frame f[4];
	int16_t ref[OUT_CAP * 2];
	int16_t got[OUT_CAP * 2];
	size_t refn;
	size_t o;

	for (size_t i = 0; i < 4; i++) {
		TASK_CHECK(make_frame(&f[i], pcm[i], rates[i], chans[i], lens[i]));
	}
	refn = expected_stream(f, 4, 1, ref, OUT_CAP);
	TASK_CHECK(refn != 0);

	for (o = 0; o < sizeof(order_caps) / sizeof(order_caps[0]); o++) {
		const size_t *caps = order_caps[o];
		size_t gotn = 0;
		qoa_player *p = qoa_player_create();
		TASK_CHECK(p != NULL);

		for (size_t i = 0; i < 4; i++) {
			/* Read before feeding, so each frame sees a different amount
				of pending output. */
			gotn += drain(p, got, gotn, 9, caps, 3);
			TASK_CHECK(qoa_player_feed(p, f[i].bytes, f[i].size) == 0);
		}
		qoa_player_finish(p);
		gotn += drain(p, got, gotn, OUT_CAP - gotn, caps, 3);

		TASK_CHECK(gotn == refn);
		TASK_CHECK(memcmp(got, ref, refn * 2 * sizeof(int16_t)) == 0);
		qoa_player_destroy(p);
	}
	return 0;
}

const struct task_case task_cases[] = {
	{"LiveRateGrid", "three_rates_interleaved", case_three_rates_interleaved},
	{"LiveRateGrid", "same_rate_cross_frame", case_same_rate_cross_frame},
	{"LiveRateGrid", "format_change_holds", case_format_change_holds},
	{"LiveRateGrid", "backpressure_retry_no_duplicates", case_backpressure_retry_no_duplicates},
	{"LiveRateGrid", "feed_read_ordering", case_feed_read_ordering},
	{"LiveRateGrid", "feed_validation_and_finish", case_feed_validation_and_finish},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
