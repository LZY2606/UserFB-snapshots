/* Offline tempo table regression for libxmp.
 *
 * Builds a small, human-readable FastTracker II XM module in memory that
 * exercises every flow-control feature the offline beat table has to mirror
 * from the real player:
 *
 *   order table: [0, 1, 2, 3, 0]      (pattern 0 is reused by two orders)
 *   pattern 0: E60/E62 finite pattern loop, EE1 pattern (row) delay
 *   pattern 1: F80 in-row BPM change, B02 order jump
 *   pattern 2: ED2 note delay, D00 pattern break
 *   pattern 3: F04 in-row speed change
 *
 * The exported table is checked tick by tick against a second context driven
 * through the public xmp_play_frame() API, so every frame range and flow
 * decision is validated against the actual renderer.
 */

#include "xmp.h"
#include "task_review/check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define TEST_CHANNELS	2
#define TEST_RATE_A	44100
#define TEST_RATE_B	48000
/* Default xmp_start_player format: signed 16-bit, stereo. */
#define FRAME_BYTES	4

struct cell {
	unsigned char fxt;
	unsigned char fxp;
};

struct pattern_spec {
	int rows;
	struct cell ev[8][TEST_CHANNELS];
};

/* ------------------------------------------------------------------ */
/* Minimal in-memory XM 1.04 writer (no instruments, no samples)      */
/* ------------------------------------------------------------------ */

struct buf {
	unsigned char *data;
	size_t len;
	size_t cap;
};

static int buf_reserve(struct buf *b, size_t extra)
{
	if (b->len + extra <= b->cap)
		return 0;
	size_t ncap = b->cap ? b->cap * 2 : 256;
	while (ncap < b->len + extra)
		ncap *= 2;
	unsigned char *nd = (unsigned char *)realloc(b->data, ncap);
	if (nd == NULL)
		return -1;
	b->data = nd;
	b->cap = ncap;
	return 0;
}

static void put8(struct buf *b, int v)
{
	if (buf_reserve(b, 1) == 0)
		b->data[b->len++] = (unsigned char)v;
}

static void put16(struct buf *b, int v)
{
	put8(b, v & 0xff);
	put8(b, (v >> 8) & 0xff);
}

static void put32(struct buf *b, long v)
{
	put8(b, v & 0xff);
	put8(b, (v >> 8) & 0xff);
	put8(b, (v >> 16) & 0xff);
	put8(b, (v >> 24) & 0xff);
}

static void put_bytes(struct buf *b, const void *p, size_t n)
{
	if (buf_reserve(b, n) == 0) {
		memcpy(b->data + b->len, p, n);
		b->len += n;
	}
}

static void put_spaces(struct buf *b, int n)
{
	int i;
	for (i = 0; i < n; i++)
		put8(b, ' ');
}

/* One packed pattern cell: an empty cell is 0x80 (packing bit set, no
 * following fields) in compressed XM encoding; an effect-only cell uses
 * the same packing bit with fx type/parameter following. */
static void put_cell(struct buf *b, const struct cell *c)
{
	if (c->fxt == 0 && c->fxp == 0) {
		put8(b, 0x80);
		return;
	}
	put8(b, 0x80 | 0x08 | 0x10);	/* fx type + fx parameter follow */
	put8(b, c->fxt);
	put8(b, c->fxp);
}

static const struct pattern_spec *build_specs(int *count, int *songlen,
					      const unsigned char **orders)
{
	static const unsigned char order_table[5] = { 0, 1, 2, 3, 0 };
	static struct pattern_spec pat[4];

	memset(pat, 0, sizeof(pat));

	/* Pattern 0: finite pattern loop plus a pattern delay. */
	pat[0].rows = 8;
	pat[0].ev[0][0].fxt = 0x0f; pat[0].ev[0][0].fxp = 0x03; /* F03 speed 3 */
	pat[0].ev[2][0].fxt = 0x0e; pat[0].ev[2][0].fxp = 0x60; /* E60 loop set */
	pat[0].ev[4][0].fxt = 0x0e; pat[0].ev[4][0].fxp = 0x62; /* E62 loop twice */
	pat[0].ev[6][0].fxt = 0x0e; pat[0].ev[6][0].fxp = 0xe1; /* EE1 row delay */

	/* Pattern 1: in-row BPM change and an order jump to position 2.
	 * FT2's E60 semantics (used in pattern 0) leave the entry jumpline at
	 * row 2, so order 1 begins on row 2 like in the real player; place
	 * the BPM change on a row that is guaranteed to be reached. */
	pat[1].rows = 8;
	pat[1].ev[2][0].fxt = 0x0f; pat[1].ev[2][0].fxp = 0x80; /* F80 bpm 128 */
	pat[1].ev[5][0].fxt = 0x0b; pat[1].ev[5][0].fxp = 0x02; /* B02 jump */

	/* Pattern 2: note delay then a pattern break into the next order. */
	pat[2].rows = 8;
	pat[2].ev[0][0].fxt = 0x0e; pat[2].ev[0][0].fxp = 0xd2; /* ED2 note delay */
	pat[2].ev[3][0].fxt = 0x0d; pat[2].ev[3][0].fxp = 0x00; /* D00 break */

	/* Pattern 3: plain rows with an in-row speed change. */
	pat[3].rows = 8;
	pat[3].ev[2][0].fxt = 0x0f; pat[3].ev[2][0].fxp = 0x04; /* F04 speed 4 */

	*count = 4;
	*songlen = 5;
	*orders = order_table;
	return pat;
}

static unsigned char *build_xm(long *out_size)
{
	int npat, songlen, i, r, ch;
	const unsigned char *orders;
	const struct pattern_spec *pat =
		build_specs(&npat, &songlen, &orders);

	struct buf b;
	memset(&b, 0, sizeof(b));

	/* File header (80 bytes). */
	put_bytes(&b, "Extended Module: ", 17);
	put_spaces(&b, 20);				/* module name */
	put8(&b, 0x1a);
	put_bytes(&b, "FastTracker v2.00", 17);		/* tracker, 20 bytes */
	put_spaces(&b, 3);
	put16(&b, 0x0104);				/* version 1.04 */
	put32(&b, 0x14 + songlen);			/* header size */
	put16(&b, songlen);
	put16(&b, 0);					/* restart position */
	put16(&b, TEST_CHANNELS);
	put16(&b, npat);
	put16(&b, 0);					/* no instruments */
	put16(&b, 0);					/* Amiga frequency table */
	put16(&b, 3);					/* default speed */
	put16(&b, 125);					/* default BPM */

	/* Order table. */
	for (i = 0; i < songlen; i++)
		put8(&b, orders[i]);

	/* Patterns (version 1.04: patterns precede instruments). */
	for (i = 0; i < npat; i++) {
		struct buf data;
		memset(&data, 0, sizeof(data));
		for (r = 0; r < pat[i].rows; r++)
			for (ch = 0; ch < TEST_CHANNELS; ch++)
				put_cell(&data, &pat[i].ev[r][ch]);

		put32(&b, 9);				/* pattern header length */
		put8(&b, 0);				/* packing */
		put16(&b, pat[i].rows);
		put16(&b, (int)data.len);
		put_bytes(&b, data.data, data.len);
		free(data.data);
	}

	*out_size = (long)b.len;
	return b.data;
}

/* ------------------------------------------------------------------ */
/* Reference playback: drive the real player one frame at a time.     */
/* ------------------------------------------------------------------ */

struct ref_frame {
	struct xmp_frame_info info;
	int pcmp_frames;
};

struct ref_run {
	struct ref_frame *frames;
	int count;
	int stopped_by_loop;
	int continued_ok;
};

static void free_ref(struct ref_run *rr)
{
	free(rr->frames);
	rr->frames = NULL;
}

static int run_reference(const unsigned char *xm, long xm_len, int rate,
			 struct ref_run *rr, int max_frames)
{
	xmp_context c;
	int ret = 0;

	memset(rr, 0, sizeof(*rr));
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);
	TASK_CHECK(xmp_start_player(c, rate, 0) == 0);

	rr->frames = (struct ref_frame *)calloc((size_t)max_frames,
						sizeof(struct ref_frame));
	TASK_CHECK(rr->frames != NULL);

	while (rr->count < max_frames) {
		struct xmp_frame_info fi;
		int rc;

		rc = xmp_play_frame(c);
		xmp_get_frame_info(c, &fi);

		if (rc < 0) {
			/* Sequence ended without a module loop. */
			break;
		}

		TASK_CHECK(fi.buffer_size > 0);
		TASK_CHECK(fi.buffer_size % FRAME_BYTES == 0);

		rr->frames[rr->count].info = fi;
		rr->frames[rr->count].pcmp_frames = fi.buffer_size / FRAME_BYTES;
		rr->count++;

		if (fi.loop_count > 0) {
			/* This frame raised loop_count: it is the rewind tick
			 * and must be excluded from the exported table, so
			 * drop it from the recorded reference stream. */
			rr->stopped_by_loop = 1;
			rr->count--;
			break;
		}
	}

	/* Default playback must keep running past the export stop point. */
	{
		struct xmp_frame_info fi;
		int rc = xmp_play_frame(c);
		xmp_get_frame_info(c, &fi);
		rr->continued_ok = (rc == 0 && fi.buffer_size > 0);
	}

	xmp_end_player(c);
	xmp_release_module(c);
	xmp_free_context(c);
	return ret;
}

/* Expected (order,row) visit count at a row-start frame of the reference
 * stream: count how often the cell appeared among preceding row starts. */
static int expected_visit(const struct ref_run *rr, int upto)
{
	const struct xmp_frame_info *cur = &rr->frames[upto].info;
	int i, n = 0;

	for (i = 0; i <= upto; i++) {
		const struct xmp_frame_info *fi = &rr->frames[i].info;
		if (fi->frame == 0 && fi->pos == cur->pos &&
		    fi->row == cur->row)
			n++;
	}
	return n;
}

static int check_table_against_ref(const struct xmp_tempo_entry *tab, int n,
				   const struct ref_run *rr, int rate)
{
	int i;
	long long cursor = 0;

	TASK_CHECK(n == rr->count);
	TASK_CHECK(rr->stopped_by_loop);
	TASK_CHECK(rr->continued_ok);

	for (i = 0; i < n; i++) {
		const struct xmp_frame_info *fi = &rr->frames[i].info;

		TASK_CHECK(tab[i].order == fi->pos);
		TASK_CHECK(tab[i].pattern == fi->pattern);
		TASK_CHECK(tab[i].row == fi->row);
		TASK_CHECK(tab[i].frame == fi->frame);
		TASK_CHECK(tab[i].speed == fi->speed);
		TASK_CHECK(tab[i].bpm == fi->bpm);
		TASK_CHECK(tab[i].frame_size == rr->frames[i].pcmp_frames);
		TASK_CHECK(tab[i].frame_start == (int)cursor);
		TASK_CHECK(tab[i].frame_size > 0);

		if (fi->frame == 0)
			TASK_CHECK(tab[i].visit == expected_visit(rr, i));

		cursor += tab[i].frame_size;
	}

	/* Every stored size must be what the mixer clock produces for this
	 * rate and the BPM in effect. */
	for (i = 0; i < n; i++) {
		double calc = (double)rate * 10.0 * 250.0 /
			      tab[i].bpm / 1000.0;
		int want = (int)calc;
		if (want < 8)
			want = 8;
		TASK_CHECK(tab[i].frame_size == want);
	}

	return 0;
}

static int normal_matches_player_44100(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	struct ref_run rr;
	int needed = 0;

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);

	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);

	TASK_CHECK(run_reference(xm, xm_len, TEST_RATE_A, &rr, 4096) == 0);
	TASK_CHECK(rr.count > 50);

	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       NULL, 0, &needed) == 0);
	TASK_CHECK(needed == rr.count);

	{
		struct xmp_tempo_entry *tab =
			(struct xmp_tempo_entry *)calloc((size_t)needed,
						sizeof(struct xmp_tempo_entry));
		TASK_CHECK(tab != NULL);
		TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
					       tab, needed, &needed) == 0);
		TASK_CHECK(check_table_against_ref(tab, needed, &rr,
						   TEST_RATE_A) == 0);
		free(tab);
	}

	free_ref(&rr);
	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

static int normal_matches_player_48000(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	struct ref_run rr_a, rr_b;
	int needed_a = 0, needed_b = 0, i;

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);

	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);

	TASK_CHECK(run_reference(xm, xm_len, TEST_RATE_A, &rr_a, 4096) == 0);
	TASK_CHECK(run_reference(xm, xm_len, TEST_RATE_B, &rr_b, 4096) == 0);

	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       NULL, 0, &needed_a) == 0);
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_B, 0, 100000,
				       NULL, 0, &needed_b) == 0);
	TASK_CHECK(needed_a == needed_b);
	TASK_CHECK(needed_a == rr_a.count);
	TASK_CHECK(needed_b == rr_b.count);

	{
		struct xmp_tempo_entry *ta = (struct xmp_tempo_entry *)
			calloc((size_t)needed_a, sizeof(struct xmp_tempo_entry));
		struct xmp_tempo_entry *tb = (struct xmp_tempo_entry *)
			calloc((size_t)needed_b, sizeof(struct xmp_tempo_entry));
		TASK_CHECK(ta != NULL && tb != NULL);

		TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
					       ta, needed_a, &needed_a) == 0);
		TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_B, 0, 100000,
					       tb, needed_b, &needed_b) == 0);
		TASK_CHECK(check_table_against_ref(ta, needed_a, &rr_a,
						   TEST_RATE_A) == 0);
		TASK_CHECK(check_table_against_ref(tb, needed_b, &rr_b,
						   TEST_RATE_B) == 0);

		/* Same musical content, different clock: positions and BPMs
		 * agree while PCM frame sizes scale with the sample rate. */
		for (i = 0; i < needed_a; i++) {
			TASK_CHECK(ta[i].order == tb[i].order);
			TASK_CHECK(ta[i].row == tb[i].row);
			TASK_CHECK(ta[i].bpm == tb[i].bpm);
			TASK_CHECK(tb[i].frame_size > ta[i].frame_size);
		}
		free(ta);
		free(tb);
	}

	free_ref(&rr_a);
	free_ref(&rr_b);
	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

/* ------------------------------------------------------------------ */
/* boundary group: query/capacity, bad indexes, tick quota            */
/* ------------------------------------------------------------------ */

static int boundary_query_and_capacity(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	int needed = 0, full;
	struct xmp_tempo_entry *tab;
	unsigned sentinel[16];

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);

	/* First pass: query the number of entries only. */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       NULL, 0, &needed) == 0);
	TASK_CHECK(needed > 0);
	full = needed;

	/* Too-small capacity: error, required count reported, no partial
	 * table is left behind in the caller's storage. */
	tab = (struct xmp_tempo_entry *)calloc((size_t)full,
					       sizeof(struct xmp_tempo_entry));
	TASK_CHECK(tab != NULL);
	memset(tab, 0xa5, (size_t)full * sizeof(struct xmp_tempo_entry));
	memcpy(sentinel, tab, sizeof(sentinel));

	needed = 0;
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       tab, full - 1, &needed) < 0);
	TASK_CHECK(needed == full);
	TASK_CHECK(memcmp(tab, sentinel, sizeof(sentinel)) == 0);

	/* Zero capacity with a non-NULL table is likewise rejected. */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       tab, 0, NULL) < 0);

	/* Exact capacity succeeds and fills every entry. */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       tab, full, &needed) == 0);
	TASK_CHECK(needed == full);
	TASK_CHECK(tab[0].frame_start == 0);
	TASK_CHECK(tab[full - 1].frame_size > 0);

	free(tab);
	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

static int boundary_bad_arguments(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	struct xmp_tempo_entry one;
	int needed = 0;

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);

	TASK_CHECK(xmp_get_tempo_table(c, 3000, 0, 100000,
				       &one, 1, &needed) < 0);	/* rate */
	TASK_CHECK(xmp_get_tempo_table(c, 900000, 0, 100000,
				       &one, 1, &needed) < 0);	/* rate */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, -1, 100000,
				       &one, 1, &needed) < 0);	/* sequence */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 99, 100000,
				       &one, 1, &needed) < 0);	/* sequence */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 0,
				       &one, 1, &needed) < 0);	/* quota */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, -3,
				       &one, 1, &needed) < 0);	/* quota */

	/* Tick quota: the scan stops at the limit and reports how many ticks
	 * it actually produced. */
	needed = 0;
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 5,
				       NULL, 0, &needed)
			== -XMP_ERROR_OVERFLOW);
	TASK_CHECK(needed == 5);

	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

/* ------------------------------------------------------------------ */
/* compatibility group: flow features, loop stop, context isolation   */
/* ------------------------------------------------------------------ */

static int compat_flow_features(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	struct ref_run rr;
	int needed = 0, i;
	int saw_order4_pattern0 = 0, saw_order0_pattern0 = 0;
	int loop_row2_max_visit = 0;
	int delay_row_ticks = 0;
	int saw_bpm128 = 0, saw_speed4 = 0;

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);
	TASK_CHECK(run_reference(xm, xm_len, TEST_RATE_A, &rr, 4096) == 0);

	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
				       NULL, 0, &needed) == 0);
	{
		struct xmp_tempo_entry *tab = (struct xmp_tempo_entry *)
			calloc((size_t)needed, sizeof(struct xmp_tempo_entry));
		TASK_CHECK(tab != NULL);
		TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_A, 0, 100000,
					       tab, needed, &needed) == 0);

		/* Loop stops the export: last entry is still inside order 4,
		 * the rewound order-0 tick is absent. */
		TASK_CHECK(tab[needed - 1].order == 4);
		TASK_CHECK(rr.stopped_by_loop);

		for (i = 0; i < needed; i++) {
			const struct xmp_tempo_entry *e = &tab[i];

			if (e->order == 0 && e->pattern == 0)
				saw_order0_pattern0 = 1;
			if (e->order == 4 && e->pattern == 0)
				saw_order4_pattern0 = 1;

			/* E62 loops rows 2..4 of pattern 0 three times. */
			if (e->order == 0 && e->row == 2 &&
			    e->visit > loop_row2_max_visit)
				loop_row2_max_visit = e->visit;

			/* EE1 doubles the ticks of pattern 0 row 6. */
			if (e->order == 0 && e->row == 6)
				delay_row_ticks++;

			if (e->bpm == 128)
				saw_bpm128 = 1;
			if (e->speed == 4)
				saw_speed4 = 1;

			/* Frames are contiguous and non-empty. */
			if (i > 0)
				TASK_CHECK(e->frame_start ==
					tab[i - 1].frame_start +
					tab[i - 1].frame_size);
		}

		TASK_CHECK(saw_order0_pattern0);
		TASK_CHECK(saw_order4_pattern0);
		TASK_CHECK(loop_row2_max_visit == 3);
		TASK_CHECK(delay_row_ticks == 6);	/* speed 3 * (1 + 1) */
		TASK_CHECK(saw_bpm128);
		TASK_CHECK(saw_speed4);

		/* The B02 jump skips pattern 1 rows 6 and 7. */
		for (i = 0; i < needed; i++) {
			if (tab[i].order == 1)
				TASK_CHECK(tab[i].row <= 5);
		}

		free(tab);
	}

	free_ref(&rr);
	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

static int compat_playing_context_untouched(void)
{
	unsigned char *xm;
	long xm_len;
	xmp_context c;
	struct xmp_frame_info before, after, next;
	unsigned char sample_before[16];
	int needed = 0;
	int rc;

	xm = build_xm(&xm_len);
	TASK_CHECK(xm != NULL);
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, xm, xm_len) == 0);
	TASK_CHECK(xmp_start_player(c, TEST_RATE_A, 0) == 0);

	/* Put the context in the middle of playback. */
	{
		int k;
		for (k = 0; k < 10; k++)
			TASK_CHECK(xmp_play_frame(c) == 0);
	}
	xmp_get_frame_info(c, &before);
	TASK_CHECK(before.buffer != NULL);
	memcpy(sample_before, before.buffer, sizeof(sample_before));

	/* The export borrows the same context that is playing. */
	TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_B, 0, 100000,
				       NULL, 0, &needed) == 0);
	TASK_CHECK(needed > 0);
	{
		struct xmp_tempo_entry *tab = (struct xmp_tempo_entry *)
			calloc((size_t)needed, sizeof(struct xmp_tempo_entry));
		TASK_CHECK(tab != NULL);
		TASK_CHECK(xmp_get_tempo_table(c, TEST_RATE_B, 0, 100000,
					       tab, needed, &needed) == 0);
		free(tab);
	}

	/* Position, tempo, loop counter and the rendered buffer survive. */
	xmp_get_frame_info(c, &after);
	TASK_CHECK(after.pos == before.pos);
	TASK_CHECK(after.row == before.row);
	TASK_CHECK(after.frame == before.frame);
	TASK_CHECK(after.speed == before.speed);
	TASK_CHECK(after.bpm == before.bpm);
	TASK_CHECK(after.loop_count == before.loop_count);
	TASK_CHECK(after.sequence == before.sequence);
	TASK_CHECK(after.buffer == before.buffer);
	TASK_CHECK(after.buffer_size == before.buffer_size);
	TASK_CHECK(memcmp(after.buffer, sample_before,
			  sizeof(sample_before)) == 0);

	/* Playback resumes and advances exactly one tick. */
	rc = xmp_play_frame(c);
	TASK_CHECK(rc == 0);
	xmp_get_frame_info(c, &next);
	TASK_CHECK(next.buffer_size > 0);
	TASK_CHECK(next.loop_count == before.loop_count);
	if (before.frame + 1 < before.speed) {
		TASK_CHECK(next.pos == before.pos);
		TASK_CHECK(next.row == before.row);
		TASK_CHECK(next.frame == before.frame + 1);
	} else {
		TASK_CHECK(next.frame == 0);
	}

	xmp_end_player(c);
	xmp_release_module(c);
	xmp_free_context(c);
	free(xm);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "normal", "table_matches_player_44100", normal_matches_player_44100 },
	{ "normal", "table_matches_player_48000", normal_matches_player_48000 },
	{ "boundary", "query_count_and_capacity", boundary_query_and_capacity },
	{ "boundary", "bad_arguments_and_tick_quota", boundary_bad_arguments },
	{ "compatibility", "flow_features_and_loop_stop", compat_flow_features },
	{ "compatibility", "playing_context_untouched",
	  compat_playing_context_untouched },
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
