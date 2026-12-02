/*
 * task_support/tracker_tempo_test.c
 *
 * Regression for the offline XM beat/tempo table API (xmp_tempo_table).
 *
 * The score is built in memory as a small but readable XM module that
 * contains, on purpose:
 *   - an in-row speed change (F08) and an in-row BPM change (F78);
 *   - a pattern row delay (EE1) that repeats the row's ticks;
 *   - a finite pattern loop (E60 ... E62) back to an earlier row;
 *   - a cross-order position jump (B05) that skips one order;
 *   - one shared pattern referenced by two different orders.
 *
 * The table is checked against a second, independently driven context that
 * calls xmp_play_frame() and derives the per-tick PCM frame count from
 * buffer_size / bytes-per-frame, at both 44100 and 48000 Hz.  The review
 * driver (task_review/driver.c) supplies main() and the task_cases table.
 */

#include "task_review/check.h"
#include "xmp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Minimal XM writer (unpacked 5-byte cells, version 1.04)             */
/* ------------------------------------------------------------------ */

#define SCORE_CHN	4
#define SCORE_ROWS	8
#define SCORE_ORDERS	8
#define SCORE_PATS	7
#define EXPECTED_TICKS	448

struct xm_buf {
	unsigned char *d;
	size_t len, cap;
};

struct score_cell {
	unsigned char note, ins, vol, fx, par;
};

struct score_pattern {
	int rows;
	struct score_cell cell[SCORE_ROWS][SCORE_CHN];
};

static void xb_reserve(struct xm_buf *b, size_t n)
{
	size_t c;
	if (b->len + n <= b->cap)
		return;
	c = b->cap ? b->cap : 4096;
	while (c < b->len + n)
		c *= 2;
	b->d = (unsigned char *)realloc(b->d, c);
	b->cap = c;
}

static void xb_u8(struct xm_buf *b, unsigned v)
{
	xb_reserve(b, 1);
	b->d[b->len++] = v;
}

static void xb_u16(struct xm_buf *b, unsigned v)
{
	xb_u8(b, v & 0xff);
	xb_u8(b, (v >> 8) & 0xff);
}

static void xb_u32(struct xm_buf *b, unsigned long v)
{
	xb_u8(b, v & 0xff);
	xb_u8(b, (v >> 8) & 0xff);
	xb_u8(b, (v >> 16) & 0xff);
	xb_u8(b, (v >> 24) & 0xff);
}

static void xb_str(struct xm_buf *b, const char *s, size_t n)
{
	size_t l = strlen(s);
	if (l > n)
		l = n;
	xb_reserve(b, n);
	memset(b->d + b->len, 0, n);
	memcpy(b->d + b->len, s, l);
	b->len += n;
}

static void score_set_fx(struct score_pattern *p, int row, int chn,
			 int fx, int par)
{
	p->cell[row][chn].fx = (unsigned char)fx;
	p->cell[row][chn].par = (unsigned char)par;
}

/* Order table:
 *   0 -> pattern 0 (tempo + row delay)
 *   1 -> pattern 1 (finite pattern loop)
 *   2 -> pattern 2 (shared pattern, first reference)
 *   3 -> pattern 3 (cross-order B05 jump to order index 5)
 *   4 -> pattern 6 (unvisited by sequence 0; becomes sequence 1 entry)
 *   5 -> pattern 2 (shared pattern, second reference, B jump target)
 *   6 -> pattern 4 (normal)
 *   7 -> pattern 5 (final)
 */
static const unsigned char score_orders[SCORE_ORDERS] = {
	0, 1, 2, 3, 6, 2, 4, 5
};

static unsigned char *score_build(size_t *out_len)
{
	struct score_pattern pats[SCORE_PATS];
	struct xm_buf b;
	int p, r, k;

	memset(&b, 0, sizeof(b));
	memset(pats, 0, sizeof(pats));
	for (p = 0; p < SCORE_PATS; p++)
		pats[p].rows = SCORE_ROWS;
	pats[6].rows = 4;	/* extra short pattern for sequence 1 */

	/* Pattern 0: inline speed, inline BPM, then a one-row pattern delay. */
	score_set_fx(&pats[0], 0, 0, 0x0f, 0x08);	/* F08: speed 6 -> 8 */
	score_set_fx(&pats[0], 2, 0, 0x0f, 0x78);	/* F78: BPM 125 -> 120 */
	score_set_fx(&pats[0], 4, 0, 0x0e, 0xe1);	/* EE1: delay 1 row */

	/* Pattern 1: finite loop from row 0 to row 2, two repetitions. */
	score_set_fx(&pats[1], 0, 0, 0x0e, 0x60);	/* E60: loop target row 0 */
	score_set_fx(&pats[1], 2, 0, 0x0e, 0x62);	/* E62: loop count 2 */

	/* Pattern 3: cross-order jump.  In libxmp's flow the B parameter is
	 * the zero-based order index reached after the jump/next-order step. */
	score_set_fx(&pats[3], 0, 0, 0x0b, 0x05);	/* B05 -> order 5 */

	/* XM file header (the loader reads the fixed 80 bytes itself). */
	xb_str(&b, "Extended Module: ", 17);
	xb_str(&b, "Task Tempo Regression", 20);
	xb_u8(&b, 0x1a);
	xb_str(&b, "TaskTempoTest", 20);	/* neutral tracker: no FT2 bugs */
	xb_u16(&b, 0x0104);		/* version 1.04 (minor-major field) */
	xb_u32(&b, 276);		/* header size: 20 + 256 order bytes */
	xb_u16(&b, SCORE_ORDERS);	/* song length */
	xb_u16(&b, 0);			/* restart position */
	xb_u16(&b, SCORE_CHN);		/* channels */
	xb_u16(&b, SCORE_PATS);		/* patterns */
	xb_u16(&b, 0);			/* instruments */
	xb_u16(&b, 0);			/* flags: Amiga period table */
	xb_u16(&b, 6);			/* default speed */
	xb_u16(&b, 125);		/* default BPM */

	xb_reserve(&b, 256);
	memset(b.d + b.len, 0, 256);
	memcpy(b.d + b.len, score_orders, SCORE_ORDERS);
	b.len += 256;

	for (p = 0; p < SCORE_PATS; p++) {
		int rows = pats[p].rows;
		int datasize = rows * SCORE_CHN * 5;
		xb_u32(&b, 9);		/* pattern header length */
		xb_u8(&b, 0);		/* packing type: none */
		xb_u16(&b, (unsigned)rows);
		xb_u16(&b, (unsigned)datasize);
		for (r = 0; r < rows; r++) {
			for (k = 0; k < SCORE_CHN; k++) {
				struct score_cell *c = &pats[p].cell[r][k];
				xb_u8(&b, c->note);
				xb_u8(&b, c->ins);
				xb_u8(&b, c->vol);
				xb_u8(&b, c->fx);
				xb_u8(&b, c->par);
			}
		}
	}

	*out_len = b.len;
	return b.d;
}

static unsigned char *g_score;
static size_t g_score_len;

static void ensure_score(void)
{
	if (g_score == NULL)
		g_score = score_build(&g_score_len);
}

static xmp_context score_context(void)
{
	xmp_context c;
	ensure_score();
	c = xmp_create_context();
	if (c == NULL)
		return NULL;
	if (xmp_load_module_from_memory(c, g_score, (long)g_score_len) != 0) {
		xmp_free_context(c);
		return NULL;
	}
	return c;
}

/* ------------------------------------------------------------------ */
/* Table helpers                                                       */
/* ------------------------------------------------------------------ */

static int table_query(xmp_context c, int rate, int seq, int max_ticks, int *n)
{
	return xmp_tempo_table(c, rate, seq, NULL, 0, max_ticks, n);
}

static int table_fill(xmp_context c, int rate, int seq, int max_ticks,
		      struct xmp_tempo_tick *tab, int capacity, int *n)
{
	return xmp_tempo_table(c, rate, seq, tab, capacity, max_ticks, n);
}

static int count_cell(const struct xmp_tempo_tick *tab, int n,
		      int order, int row)
{
	int i, c = 0;
	for (i = 0; i < n; i++) {
		if (tab[i].order == order && tab[i].row == row)
			c++;
	}
	return c;
}

/* ------------------------------------------------------------------ */
/* Reference playback cross-check                                      */
/* ------------------------------------------------------------------ */

/*
 * Drive a fresh context with xmp_play_frame() and compare every table tick
 * against the real frame info and the PCM frame span derived from
 * buffer_size / bytes-per-frame.  After the last table tick, perform the
 * single boundary call and require the player to report the sequence loop
 * (loop_count becomes 1) exactly there; then keep playing to prove default
 * playback continues.
 *
 * Returns 0 when every TASK_CHECK passed, 1 on the first failure.
 */
static int verify_against_playback(int rate,
				    const struct xmp_tempo_tick *tab, int n,
				    int *out_trigger_loop)
{
	xmp_context c;
	struct xmp_module_info mi;
	long cumulative = 0;
	int i;
	int bytes_per_frame;
	int loop_after_last = -1;
	int trigger_loop = -1;

	ensure_score();
	c = xmp_create_context();
	TASK_CHECK(c != NULL);
	TASK_CHECK(xmp_load_module_from_memory(c, g_score, (long)g_score_len) == 0);
	xmp_get_module_info(c, &mi);
	TASK_CHECK(mi.num_sequences == 2);

	/* format 0: 16-bit stereo -> 2 samples * 2 bytes = 4 bytes/frame */
	TASK_CHECK(xmp_start_player(c, rate, 0) == 0);
	bytes_per_frame = 2 * 2;

	for (i = 0; i < n; i++) {
		struct xmp_frame_info fi;
		int rc = xmp_play_frame(c);
		int frames_this_tick;
		xmp_get_frame_info(c, &fi);

		TASK_CHECK(rc == 0);
		TASK_CHECK(fi.buffer_size > 0);
		TASK_CHECK((fi.buffer_size % bytes_per_frame) == 0);
		frames_this_tick = fi.buffer_size / bytes_per_frame;

		TASK_CHECK(tab[i].order == fi.pos);
		TASK_CHECK(tab[i].pattern == fi.pattern);
		TASK_CHECK(tab[i].row == fi.row);
		TASK_CHECK(tab[i].tick == fi.frame);
		TASK_CHECK(tab[i].speed == fi.speed);
		TASK_CHECK(tab[i].bpm == fi.bpm);

		TASK_CHECK(tab[i].frame_start == (int)cumulative);
		cumulative += frames_this_tick;
		TASK_CHECK(tab[i].frame_end == (int)cumulative);
		TASK_CHECK(tab[i].frame_end - tab[i].frame_start == frames_this_tick);

		loop_after_last = fi.loop_count;
	}
	TASK_CHECK(loop_after_last == 0);

	/* Boundary call: the rollover tick that triggers the first loop. */
	{
		struct xmp_frame_info fi;
		int rc = xmp_play_frame(c);
		xmp_get_frame_info(c, &fi);
		trigger_loop = fi.loop_count;
		TASK_CHECK(rc >= 0);	/* looping module keeps playing */
		TASK_CHECK(fi.loop_count == 1);
		TASK_CHECK(fi.pos == 0 && fi.row == 0);
		TASK_CHECK(fi.pattern == score_orders[0]);
	}
	if (out_trigger_loop != NULL)
		*out_trigger_loop = trigger_loop;

	/* Default playback must continue normally after the loop boundary. */
	for (i = 0; i < 96; i++) {
		struct xmp_frame_info fi;
		TASK_CHECK(xmp_play_frame(c) == 0);
		xmp_get_frame_info(c, &fi);
		TASK_CHECK(fi.buffer_size > 0);
		TASK_CHECK(fi.loop_count >= 1);
	}

	xmp_end_player(c);
	xmp_release_module(c);
	xmp_free_context(c);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: normal                                                       */
/* ------------------------------------------------------------------ */

static int case_normal_table_contents(void)
{
	xmp_context c;
	struct xmp_tempo_tick *tab;
	int n = 0, rc, i;
	const int expected_ts_44100_at_125 = 110250 / 125; /* 882 */
	const int expected_ts_44100_at_120 = 110250 / 120; /* 918 */

	c = score_context();
	TASK_CHECK(c != NULL);

	rc = table_query(c, 44100, 0, 200000, &n);
	TASK_CHECK(rc == 0);
	TASK_CHECK(n == EXPECTED_TICKS);

	tab = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*tab));
	TASK_CHECK(tab != NULL);
	rc = table_fill(c, 44100, 0, 200000, tab, n, &n);
	TASK_CHECK(rc == 0);
	TASK_CHECK(n == EXPECTED_TICKS);

	/* First tick starts at frame 0 of order 0 / pattern 0 / row 0. */
	TASK_CHECK(tab[0].order == 0);
	TASK_CHECK(tab[0].pattern == score_orders[0]);
	TASK_CHECK(tab[0].row == 0);
	TASK_CHECK(tab[0].access == 1);
	TASK_CHECK(tab[0].tick == 0);
	TASK_CHECK(tab[0].frame_start == 0);
	TASK_CHECK(tab[0].speed == 8);	/* F08 on the row is live at tick 0 */
	TASK_CHECK(tab[0].bpm == 125);	/* header BPM before F78 */
	TASK_CHECK(tab[0].frame_end == expected_ts_44100_at_125);

	/* Global integer frame ranges are contiguous and use the exact
	 * mixer truncation for the tick's own BPM (no duration averaging). */
	for (i = 0; i < n; i++) {
		int want_ts = 110250 / tab[i].bpm;	/* rate*time_factor*rrate/1000 */
		TASK_CHECK(tab[i].frame_end > tab[i].frame_start);
		TASK_CHECK(tab[i].frame_end - tab[i].frame_start == want_ts);
		TASK_CHECK(tab[i].bpm == 125 || tab[i].bpm == 120);
		if (i > 0)
			TASK_CHECK(tab[i].frame_start == tab[i - 1].frame_end);
	}
	TASK_CHECK(tab[n - 1].frame_end == 410688);

	/* Row delay EE1 on order 0 row 4 stretches the visit to
	 * speed * (1 + delay) = 8 * 2 = 16 actual ticks at the new BPM. */
	TASK_CHECK(count_cell(tab, n, 0, 4) == 16);
	for (i = 0; i < n; i++) {
		if (tab[i].order == 0 && tab[i].row == 4) {
			TASK_CHECK(tab[i].access == 1);
			TASK_CHECK(tab[i].speed == 8);
			TASK_CHECK(tab[i].bpm == 120);
			TASK_CHECK(tab[i].frame_end - tab[i].frame_start ==
				   expected_ts_44100_at_120);
		}
	}

	/* Inline BPM change boundary: rows 0-1 still at 125 (16 ticks),
	 * from row 2 on the whole remaining sequence runs at 120. */
	TASK_CHECK(count_cell(tab, n, 0, 0) == 8);
	TASK_CHECK(count_cell(tab, n, 0, 1) == 8);
	for (i = 0; i < n; i++) {
		if (tab[i].order == 0 && tab[i].row <= 1)
			TASK_CHECK(tab[i].bpm == 125);
		if (tab[i].order == 0 && tab[i].row >= 2)
			TASK_CHECK(tab[i].bpm == 120);
	}

	/* Finite pattern loop E60/E62: rows 0-2 of order 1 are visited three
	 * times with access counts 1,2,3 and eight ticks per visit. */
	{
		int r, a;
		for (r = 0; r <= 2; r++) {
			TASK_CHECK(count_cell(tab, n, 1, r) == 24); /* 3 visits * 8 */
			for (a = 1; a <= 3; a++) {
				int j, hits = 0;
				for (j = 0; j < n; j++) {
					if (tab[j].order == 1 && tab[j].row == r &&
					    tab[j].access == a)
						hits++;
				}
				TASK_CHECK(hits == 8);
			}
		}
		TASK_CHECK(count_cell(tab, n, 1, 3) == 8); /* loop exits normally */
	}

	/* Cross-order B05 jump: order 3 contributes only its first row's
	 * eight ticks, and execution continues at order 5 (shared pattern 2). */
	TASK_CHECK(count_cell(tab, n, 3, 0) == 8);
	TASK_CHECK(count_cell(tab, n, 3, 1) == 0);
	{
		int i3 = -1, i5 = -1, i;
		for (i = 0; i < n; i++) {
			if (tab[i].order == 3 && tab[i].row == 0 && i3 < 0)
				i3 = i;
			if (tab[i].order == 5 && tab[i].row == 0 &&
			    tab[i].access == 1 && i5 < 0 && i > i3)
				i5 = i;
		}
		TASK_CHECK(i3 >= 0 && i5 > i3);
		TASK_CHECK(tab[i5].pattern == 2);
	}

	/* Same pattern (2) referenced by two different orders (2 and 5),
	 * each with a full eight-row visit; timeline spans are ordered. */
	{
		int first2 = -1, last2o2 = -1, first5 = -1, last5 = -1, i;
		for (i = 0; i < n; i++) {
			if (tab[i].pattern == 2 && tab[i].order == 2) {
				if (first2 < 0) first2 = i;
				last2o2 = i;
			}
			if (tab[i].pattern == 2 && tab[i].order == 5) {
				if (first5 < 0) first5 = i;
				last5 = i;
			}
		}
		TASK_CHECK(first2 >= 0 && last2o2 >= first2);
		TASK_CHECK(first5 >= 0 && last5 >= first5);
		TASK_CHECK(count_cell(tab, n, 2, 0) == 8);
		TASK_CHECK(count_cell(tab, n, 2, 7) == 8);
		TASK_CHECK(count_cell(tab, n, 5, 0) == 8);
		TASK_CHECK(count_cell(tab, n, 5, 7) == 8);
		TASK_CHECK(tab[last2o2].frame_end <= tab[first5].frame_start);
	}

	free(tab);
	xmp_release_module(c);
	xmp_free_context(c);
	return 0;
}

static int case_normal_playback_44100(void)
{
	xmp_context c;
	struct xmp_tempo_tick *tab;
	int n = 0, rc, trigger_loop = -1;

	c = score_context();
	TASK_CHECK(c != NULL);
	rc = table_query(c, 44100, 0, 200000, &n);
	TASK_CHECK(rc == 0 && n == EXPECTED_TICKS);
	tab = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*tab));
	TASK_CHECK(tab != NULL);
	rc = table_fill(c, 44100, 0, 200000, tab, n, &n);
	TASK_CHECK(rc == 0);
	xmp_release_module(c);
	xmp_free_context(c);

	/* A separate context renders the real PCM clock for comparison. */
	TASK_CHECK(verify_against_playback(44100, tab, n, &trigger_loop) == 0);
	TASK_CHECK(trigger_loop == 1);

	free(tab);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: boundary                                                     */
/* ------------------------------------------------------------------ */

static int case_boundary_capacity_and_indices(void)
{
	xmp_context c;
	struct xmp_tempo_tick *full;
	struct xmp_tempo_tick *short_buf;
	struct xmp_tempo_tick *exact;
	unsigned char sentinel[64];
	int n = 0, n1 = 0, rc, i;
	const int short_cap = EXPECTED_TICKS - 1;

	c = score_context();
	TASK_CHECK(c != NULL);

	/* Query first. */
	rc = table_query(c, 44100, 0, 200000, &n);
	TASK_CHECK(rc == 0);
	TASK_CHECK(n == EXPECTED_TICKS);

	full = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*full));
	TASK_CHECK(full != NULL);
	rc = table_fill(c, 44100, 0, 200000, full, n, &n);
	TASK_CHECK(rc == 0 && n == EXPECTED_TICKS);

	/* Capacity one short: required count is returned separately and the
	 * caller buffer must not receive a partial table. */
	short_buf = (struct xmp_tempo_tick *)calloc((size_t)short_cap,
						   sizeof(*short_buf));
	TASK_CHECK(short_buf != NULL);
	memset(sentinel, 0xa5, sizeof(sentinel));
	memcpy(short_buf, sentinel, sizeof(sentinel));
	n = 0;
	rc = xmp_tempo_table(c, 44100, 0, short_buf, short_cap, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);
	TASK_CHECK(n == EXPECTED_TICKS);
	for (i = 0; i < (int)sizeof(sentinel); i++)
		TASK_CHECK(((unsigned char *)short_buf)[i] == 0xa5);
	free(short_buf);

	/* Capacity exactly fits: success and identical contents. */
	exact = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*exact));
	TASK_CHECK(exact != NULL);
	n = 0;
	rc = table_fill(c, 44100, 0, 200000, exact, EXPECTED_TICKS, &n);
	TASK_CHECK(rc == 0);
	TASK_CHECK(n == EXPECTED_TICKS);
	TASK_CHECK(memcmp(exact, full, (size_t)n * sizeof(*full)) == 0);
	free(exact);

	/* Non-NULL table with zero capacity is rejected. */
	n = 0;
	rc = xmp_tempo_table(c, 44100, 0, full, 0, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);

	/* Bad sequence indices. */
	n = 0;
	rc = xmp_tempo_table(c, 44100, -1, full, n, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);
	n = 0;
	rc = xmp_tempo_table(c, 44100, 99, full, n, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);

	/* The second scanned sequence (the skipped extra order) is valid and
	 * exports its own short table starting at its entry order 4. */
	rc = table_query(c, 44100, 1, 200000, &n1);
	TASK_CHECK(rc == 0);
	TASK_CHECK(n1 == 24);	/* 4 rows * speed 6 */
	{
		struct xmp_tempo_tick *t1 = (struct xmp_tempo_tick *)
			calloc((size_t)n1, sizeof(*t1));
		TASK_CHECK(t1 != NULL);
		rc = table_fill(c, 44100, 1, 200000, t1, n1, &n1);
		TASK_CHECK(rc == 0 && n1 == 24);
		TASK_CHECK(t1[0].order == 4);
		TASK_CHECK(t1[0].pattern == 6);
		TASK_CHECK(t1[n1 - 1].order == 4);
		free(t1);
	}

	/* Bad sample rates and bad tick cap. */
	n = 0;
	rc = xmp_tempo_table(c, 100, 0, full, n, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);
	n = 0;
	rc = xmp_tempo_table(c, 999999, 0, full, n, 200000, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);
	n = 0;
	rc = xmp_tempo_table(c, 44100, 0, full, n, 0, &n);
	TASK_CHECK(rc == -XMP_ERROR_INVALID);

	/* NULL count and NULL context are rejected. */
	TASK_CHECK(xmp_tempo_table(c, 44100, 0, full, n, 200000, NULL)
		   == -XMP_ERROR_INVALID);
	TASK_CHECK(xmp_tempo_table(NULL, 44100, 0, full, n, 200000, &n)
		   == -XMP_ERROR_INVALID);

	free(full);
	xmp_release_module(c);
	xmp_free_context(c);

	/* A context with no loaded module reports the state error. */
	{
		xmp_context empty = xmp_create_context();
		int nn = 0;
		TASK_CHECK(empty != NULL);
		rc = xmp_tempo_table(empty, 44100, 0, NULL, 0, 200000, &nn);
		TASK_CHECK(rc == -XMP_ERROR_STATE);
		xmp_free_context(empty);
	}
	return 0;
}

static int case_boundary_tick_limit(void)
{
	xmp_context c;
	struct xmp_tempo_tick *full;
	struct xmp_tempo_tick *prefix;
	int n = 0, np = 0, rc, i;

	c = score_context();
	TASK_CHECK(c != NULL);
	rc = table_query(c, 44100, 0, 200000, &n);
	TASK_CHECK(rc == 0 && n == EXPECTED_TICKS);
	full = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*full));
	TASK_CHECK(full != NULL);
	rc = table_fill(c, 44100, 0, 200000, full, n, &n);
	TASK_CHECK(rc == 0);

	/* Small caller cap: explicit over-limit return with the prefix count. */
	prefix = (struct xmp_tempo_tick *)calloc(64, sizeof(*prefix));
	TASK_CHECK(prefix != NULL);
	np = 0;
	rc = xmp_tempo_table(c, 44100, 0, prefix, 64, 4, &np);
	TASK_CHECK(rc == -XMP_ERROR_TICK_LIMIT);
	TASK_CHECK(rc == -9);
	TASK_CHECK(np == 4);
	for (i = 0; i < 4; i++)
		TASK_CHECK(memcmp(&prefix[i], &full[i], sizeof(*prefix)) == 0);

	/* Query mode with the same cap reports the capped count and code. */
	np = 0;
	rc = xmp_tempo_table(c, 48000, 0, NULL, 0, 3, &np);
	TASK_CHECK(rc == -XMP_ERROR_TICK_LIMIT);
	TASK_CHECK(np == 3);

	/* A cap above the real length completes normally. */
	np = 0;
	rc = table_query(c, 44100, 0, 1000000, &np);
	TASK_CHECK(rc == 0);
	TASK_CHECK(np == EXPECTED_TICKS);

	free(prefix);
	free(full);
	xmp_release_module(c);
	xmp_free_context(c);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Group: compatibility                                                */
/* ------------------------------------------------------------------ */

static int case_compatibility_rate_48000(void)
{
	xmp_context c;
	struct xmp_tempo_tick *t44, *t48;
	int n44 = 0, n48 = 0, rc, i;

	c = score_context();
	TASK_CHECK(c != NULL);

	rc = table_query(c, 44100, 0, 200000, &n44);
	TASK_CHECK(rc == 0 && n44 == EXPECTED_TICKS);
	rc = table_query(c, 48000, 0, 200000, &n48);
	TASK_CHECK(rc == 0 && n48 == EXPECTED_TICKS);

	t44 = (struct xmp_tempo_tick *)calloc((size_t)n44, sizeof(*t44));
	t48 = (struct xmp_tempo_tick *)calloc((size_t)n48, sizeof(*t48));
	TASK_CHECK(t44 != NULL && t48 != NULL);
	rc = table_fill(c, 44100, 0, 200000, t44, n44, &n44);
	TASK_CHECK(rc == 0);
	rc = table_fill(c, 48000, 0, 200000, t48, n48, &n48);
	TASK_CHECK(rc == 0);
	xmp_release_module(c);
	xmp_free_context(c);

	/* Score topology and clock state are rate independent. */
	for (i = 0; i < n44; i++) {
		TASK_CHECK(t48[i].order == t44[i].order);
		TASK_CHECK(t48[i].pattern == t44[i].pattern);
		TASK_CHECK(t48[i].row == t44[i].row);
		TASK_CHECK(t48[i].access == t44[i].access);
		TASK_CHECK(t48[i].tick == t44[i].tick);
		TASK_CHECK(t48[i].speed == t44[i].speed);
		TASK_CHECK(t48[i].bpm == t44[i].bpm);

		/* Exact integer mixer frame counts at each rate. */
		TASK_CHECK(t44[i].frame_end - t44[i].frame_start ==
			   110250 / t44[i].bpm);
		TASK_CHECK(t48[i].frame_end - t48[i].frame_start ==
			   120000 / t48[i].bpm);
		if (i > 0) {
			TASK_CHECK(t48[i].frame_start == t48[i - 1].frame_end);
		}
	}
	TASK_CHECK(t48[0].frame_start == 0);
	TASK_CHECK(t48[0].frame_end == 960);	/* 120000 / 125 */
	/* Last tick is BPM 120 -> 1000 frames at 48 kHz. */
	TASK_CHECK(t48[n48 - 1].frame_end - t48[n48 - 1].frame_start == 1000);

	/* The 48 kHz table must also align with a real 48 kHz context and
	 * hit the same loop boundary at tick 448. */
	TASK_CHECK(verify_against_playback(48000, t48, n48, NULL) == 0);

	free(t44);
	free(t48);
	return 0;
}

static int case_compatibility_shared_patterns(void)
{
	xmp_context c;
	struct xmp_tempo_tick *tab;
	int n = 0, rc, i;
	int orders_with_pattern2[2] = { -1, -1 };
	int visits = 0;

	c = score_context();
	TASK_CHECK(c != NULL);
	rc = table_query(c, 44100, 0, 200000, &n);
	TASK_CHECK(rc == 0 && n == EXPECTED_TICKS);
	tab = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*tab));
	TASK_CHECK(tab != NULL);
	rc = table_fill(c, 44100, 0, 200000, tab, n, &n);
	TASK_CHECK(rc == 0);

	/* Collect the distinct output orders that reference pattern 2. */
	for (i = 0; i < n; i++) {
		if (tab[i].pattern == 2 && tab[i].tick == 0 &&
		    tab[i].row == 0 && tab[i].access == 1) {
			if (orders_with_pattern2[0] < 0)
				orders_with_pattern2[0] = tab[i].order;
			else if (tab[i].order != orders_with_pattern2[0] &&
				 orders_with_pattern2[1] < 0)
				orders_with_pattern2[1] = tab[i].order;
		}
	}
	TASK_CHECK(orders_with_pattern2[0] == 2);
	TASK_CHECK(orders_with_pattern2[1] == 5);

	/* Both references are full independent visits and the walk did not
	 * stop on the repeated order/pattern/row identity. */
	TASK_CHECK(count_cell(tab, n, 2, 0) == 8);
	TASK_CHECK(count_cell(tab, n, 5, 0) == 8);
	TASK_CHECK(n == EXPECTED_TICKS);
	for (i = 0; i < n; i++) {
		if (tab[i].pattern == 2)
			visits++;
	}
	TASK_CHECK(visits == 128);	/* two orders * 8 rows * 8 ticks */

	/* The second reference is reached through the B jump and sits after
	 * the first reference on the PCM timeline. */
	{
		long end_first = -1, start_second = -1;
		for (i = 0; i < n; i++) {
			if (tab[i].order == 2 && tab[i].pattern == 2)
				end_first = tab[i].frame_end;
			if (tab[i].order == 5 && tab[i].pattern == 2 &&
			    tab[i].row == 0 && tab[i].tick == 0)
				start_second = tab[i].frame_start;
		}
		TASK_CHECK(end_first >= 0 && start_second >= 0);
		TASK_CHECK(start_second > end_first);
	}

	free(tab);
	xmp_release_module(c);
	xmp_free_context(c);
	return 0;
}

static int case_compatibility_live_context_undisturbed(void)
{
	xmp_context live, loaded;
	struct xmp_tempo_tick *tab_live48, *tab_live44, *tab_loaded44;
	struct xmp_frame_info before, after;
	int n = 0, n44 = 0, rc, i;

	live = score_context();
	TASK_CHECK(live != NULL);
	TASK_CHECK(xmp_start_player(live, 44100, 0) == 0);

	/* Advance the live context a little so it is genuinely playing. */
	for (i = 0; i < 25; i++)
		TASK_CHECK(xmp_play_frame(live) == 0);
	xmp_get_frame_info(live, &before);
	TASK_CHECK(before.buffer_size > 0);
	TASK_CHECK(before.loop_count == 0);

	/* Export at a DIFFERENT rate on the playing context. */
	rc = table_query(live, 48000, 0, 200000, &n);
	TASK_CHECK(rc == 0 && n == EXPECTED_TICKS);
	tab_live48 = (struct xmp_tempo_tick *)calloc((size_t)n, sizeof(*tab_live48));
	TASK_CHECK(tab_live48 != NULL);
	rc = table_fill(live, 48000, 0, 200000, tab_live48, n, &n);
	TASK_CHECK(rc == 0);

	/* The export must not move the position, reset the buffer or change
	 * the playback clock of the same context. */
	xmp_get_frame_info(live, &after);
	TASK_CHECK(after.pos == before.pos);
	TASK_CHECK(after.pattern == before.pattern);
	TASK_CHECK(after.row == before.row);
	TASK_CHECK(after.frame == before.frame);
	TASK_CHECK(after.speed == before.speed);
	TASK_CHECK(after.bpm == before.bpm);
	TASK_CHECK(after.loop_count == before.loop_count);
	TASK_CHECK(after.buffer_size == before.buffer_size);
	/* Still on the 44.1 kHz clock: 918 frames/tick at BPM 120 * 4 bytes. */
	TASK_CHECK(after.buffer_size == 918 * 4);

	/* Export at 44100 from the playing context and compare with an export
	 * from a never-started context: results must be identical. */
	n44 = 0;
	rc = table_query(live, 44100, 0, 200000, &n44);
	TASK_CHECK(rc == 0 && n44 == EXPECTED_TICKS);
	tab_live44 = (struct xmp_tempo_tick *)calloc((size_t)n44, sizeof(*tab_live44));
	TASK_CHECK(tab_live44 != NULL);
	rc = table_fill(live, 44100, 0, 200000, tab_live44, n44, &n44);
	TASK_CHECK(rc == 0);

	loaded = score_context();
	TASK_CHECK(loaded != NULL);
	{
		int nld = 0;
		tab_loaded44 = (struct xmp_tempo_tick *)
			calloc((size_t)EXPECTED_TICKS, sizeof(*tab_loaded44));
		TASK_CHECK(tab_loaded44 != NULL);
		rc = table_fill(loaded, 44100, 0, 200000, tab_loaded44,
				EXPECTED_TICKS, &nld);
		TASK_CHECK(rc == 0 && nld == EXPECTED_TICKS);
		TASK_CHECK(memcmp(tab_live44, tab_loaded44,
				  (size_t)n44 * sizeof(*tab_live44)) == 0);
		free(tab_loaded44);
		xmp_release_module(loaded);
		xmp_free_context(loaded);
	}

	/* The 48 kHz export keeps the same topology and its own frame sizes. */
	for (i = 0; i < n44; i++) {
		TASK_CHECK(tab_live48[i].order == tab_live44[i].order);
		TASK_CHECK(tab_live48[i].row == tab_live44[i].row);
		TASK_CHECK(tab_live48[i].frame_end - tab_live48[i].frame_start ==
			   120000 / tab_live48[i].bpm);
	}

	/* Playback on the disturbed context continues and advances. */
	{
		int row0 = after.row, frame0 = after.frame;
		for (i = 0; i < 128; i++) {
			struct xmp_frame_info fi;
			TASK_CHECK(xmp_play_frame(live) == 0);
			xmp_get_frame_info(live, &fi);
			TASK_CHECK(fi.buffer_size > 0);
		}
		xmp_get_frame_info(live, &after);
		TASK_CHECK(after.row != row0 || after.frame != frame0 ||
			   after.loop_count > 0);
	}

	free(tab_live48);
	free(tab_live44);
	xmp_end_player(live);
	xmp_release_module(live);
	xmp_free_context(live);
	return 0;
}

/* ------------------------------------------------------------------ */
/* task_review registration                                            */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
	{ "normal", "table_contents_follow_score", case_normal_table_contents },
	{ "normal", "playback_pcm_alignment_44100", case_normal_playback_44100 },
	{ "boundary", "capacity_query_and_bad_indices", case_boundary_capacity_and_indices },
	{ "boundary", "caller_tick_limit_explicit", case_boundary_tick_limit },
	{ "compatibility", "sample_rate_48000_alignment", case_compatibility_rate_48000 },
	{ "compatibility", "shared_pattern_multiple_orders", case_compatibility_shared_patterns },
	{ "compatibility", "playing_context_undisturbed", case_compatibility_live_context_undisturbed },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
