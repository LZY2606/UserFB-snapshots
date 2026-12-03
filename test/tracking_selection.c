/*
 * Tracking ("glyph-following") selection checks.
 *
 * Every case drives the library through real tsm_vte_input() control
 * sequences and the public screen/selection/draw APIs; no internal state is
 * touched directly. The three required groups are:
 *   glyph_moves    - double-width glyph shift and clipping integrity
 *   fragment_copy  - discontinuous selections created by inserts/overwrites
 *   history_drag   - scrollback trimming and continued dragging
 * plus the default-mode, real-space, reverse-drag, repeat-copy and
 * alternate-screen control cases.
 */

#include "../task_support/check.h"
#include "../task_support/fixture.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char ZHONG[] = "\xe4\xb8\xad";	/* U+4E2D, 3 UTF-8 bytes */

static int copy_now(struct tsm_screen *s, char **text)
{
	free(*text);
	*text = NULL;
	return tsm_screen_selection_copy(s, text);
}

static unsigned inv_count(const struct picture *p, unsigned y)
{
	unsigned x, n = 0;

	for (x = 0; x < 24; ++x)
		n += !!p->inv[y][x];
	return n;
}

/*
 * glyph_moves
 */

static int wide_ich_continuation(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "A" "中BCD");	/* A 中(1-2) B C D */
	tsm_screen_selection_start(s, 1, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, ZHONG, 3) == 0);
	text = NULL;

	/* ICH on the continuation cell splits nothing: the glyph dies */
	feed(v, "\x1b[1;3H\x1b[@");
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 0 && p.width[0][1] == 1);
	TASK_CHECK(p.ch[0][2] == 0 && p.ch[0][3] == 0 &&
		   p.ch[0][4] == 'B');
	TASK_CHECK(p.inv[0][1] == 0 && p.inv[0][2] == 0);

	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int wide_dch_continuation(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "A" "中BCD");

	/* B is selected before the edit and must move with its identity */
	tsm_screen_selection_start(s, 3, 0);
	feed(v, "\x1b[1;3H\x1b[P");	/* DCH on continuation cell */
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 0 && p.width[0][1] == 1);
	TASK_CHECK(p.ch[0][2] == 'B' && p.width[0][2] == 1);
	TASK_CHECK(p.width[0][1] != 2 && p.width[0][2] != 2);
	TASK_CHECK(p.inv[0][2] == 1);

	n = copy_now(s, &text);
	TASK_CHECK(n == 1 && text[0] == 'B');
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int wide_moves_whole(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "A" "中BCD");
	tsm_screen_selection_start(s, 1, 0);	/* whole wide glyph */

	/* ICH on the lead cell moves the whole glyph two columns right */
	feed(v, "\x1b[1;2H\x1b[@");
	image(s, &p);
	TASK_CHECK(p.ch[0][2] == 0x4e2d && p.width[0][2] == 2);
	TASK_CHECK(p.width[0][3] == 0 && p.ch[0][1] == 0);
	TASK_CHECK(p.inv[0][2] == 1 && p.inv[0][3] == 1);
	TASK_CHECK(p.inv[0][1] == 0);

	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, ZHONG, 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int wide_edge_clip(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "\x1b[1;7H" "中");	/* cols 6-7 of an 8-col screen */
	tsm_screen_selection_start(s, 6, 0);
	feed(v, "\x1b[1;7H\x1b[@");	/* push it beyond the right edge */
	image(s, &p);
	TASK_CHECK(p.ch[0][6] == 0 && p.width[0][6] == 1);
	TASK_CHECK(p.ch[0][7] == 0 && p.inv[0][6] == 0);

	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int wide_resize_clip(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "A" "中B");
	tsm_screen_selection_start(s, 1, 0);	/* the wide glyph */

	TASK_CHECK(tsm_screen_resize(s, 2, 3) == 0);
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;

	/* widening back must not resurrect the clipped glyph or membership */
	TASK_CHECK(tsm_screen_resize(s, 8, 3) == 0);
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 0 && p.inv[0][1] == 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int default_mode_wide_rules(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	/* tracking disabled: classic coordinate selection, but the wide-glyph
	 * integrity rules still apply */
	setup(&s, &v);
	feed(v, "A" "中BCD");
	tsm_screen_selection_start(s, 3, 0);
	tsm_screen_selection_target(s, 4, 0);
	feed(v, "\x1b[1;3H\x1b[P");
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 0 && p.width[0][1] == 1);
	TASK_CHECK(p.ch[0][2] == 'B' && p.ch[0][3] == 'C');

	/* the fixed endpoints now cover C and D, the classic copy format */
	n = copy_now(s, &text);
	TASK_CHECK(n == 2 && memcmp(text, "CD", 2) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

/*
 * fragment_copy
 */

static int ich_insert_gap(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "ABCDE");
	tsm_screen_selection_start(s, 1, 0);
	tsm_screen_selection_target(s, 3, 0);	/* BCD */

	feed(v, "\x1b[1;3H\x1b[2@");		/* two blank columns before C */
	image(s, &p);
	TASK_CHECK(p.ch[0][1] == 'B' && p.ch[0][4] == 'C' &&
		   p.ch[0][5] == 'D');
	TASK_CHECK(p.ch[0][2] == 0 && p.ch[0][3] == 0);
	TASK_CHECK(p.inv[0][1] && p.inv[0][4] && p.inv[0][5]);
	TASK_CHECK(!p.inv[0][2] && !p.inv[0][3]);

	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "BCD", 3) == 0);
	text = NULL;

	/* filling the gap must not add the new glyphs to the selection */
	feed(v, "\x1b[1;3Hxy");
	image(s, &p);
	TASK_CHECK(p.ch[0][2] == 'x' && p.ch[0][3] == 'y');
	TASK_CHECK(!p.inv[0][2] && !p.inv[0][3]);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "BCD", 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int overwrite_drops_member(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "ABCDE");
	tsm_screen_selection_start(s, 1, 0);
	tsm_screen_selection_target(s, 3, 0);

	feed(v, "\x1b[1;3HX");			/* overwrite C */
	image(s, &p);
	TASK_CHECK(p.inv[0][1] && !p.inv[0][2] && p.inv[0][3]);
	n = copy_now(s, &text);
	TASK_CHECK(n == 2 && memcmp(text, "BD", 2) == 0);
	text = NULL;

	/* a fresh drag from B's position may now include the new X */
	tsm_screen_selection_start(s, 1, 0);
	tsm_screen_selection_target(s, 3, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "BXD", 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int written_space_selectable(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "a b");				/* col 3 stays unwritten */
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 3, 0);
	image(s, &p);
	TASK_CHECK(p.inv[0][1] == 1);		/* the real U+0020 */
	TASK_CHECK(p.inv[0][3] == 0);		/* unwritten cell excluded */

	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "a b", 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int unwritten_start_swallow(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "a b");

	tsm_screen_selection_start(s, 7, 0);	/* unwritten */
	tsm_screen_selection_target(s, 0, 0);	/* must produce nothing */
	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;

	/* the next valid start starts a fresh drag */
	tsm_screen_selection_start(s, 2, 0);	/* 'b' */
	tsm_screen_selection_target(s, 0, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "a b", 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int reverse_drag(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "hello");
	tsm_screen_selection_start(s, 4, 0);
	tsm_screen_selection_target(s, 0, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 5 && memcmp(text, "hello", 5) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int repeat_copy_stable(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p1, p2;
	char *a = NULL, *b = NULL;
	int na, nb;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "ABCDE");
	tsm_screen_selection_start(s, 1, 0);
	tsm_screen_selection_target(s, 3, 0);
	na = copy_now(s, &a);
	image(s, &p1);
	nb = copy_now(s, &b);			/* reading changes no state */
	image(s, &p2);
	TASK_CHECK(na == 3 && na == nb && memcmp(a, b, 3) == 0);
	TASK_CHECK(memcmp(p1.inv, p2.inv, sizeof(p1.inv)) == 0);
	free(a);
	free(b);
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int word_tracking(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "hello world");
	tsm_screen_selection_word(s, 2, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 5 && memcmp(text, "hello", 5) == 0);
	text = NULL;

	/* the word keeps its membership through an insert */
	feed(v, "\x1b[1;1H\x1b[@");
	n = copy_now(s, &text);
	TASK_CHECK(n == 5 && memcmp(text, "hello", 5) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int mode_toggle_and_default(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	feed(v, "ABC");
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 2, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "ABC", 3) == 0);
	text = NULL;

	tsm_screen_selection_set_tracking(s, true);	/* clears */
	n = copy_now(s, &text);
	TASK_CHECK(n == -ENOENT);
	tsm_screen_selection_set_tracking(s, true);	/* repeat is a no-op */
	n = copy_now(s, &text);
	TASK_CHECK(n == -ENOENT);

	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 2, 0);
	tsm_screen_selection_set_tracking(s, false);	/* clears again */
	n = copy_now(s, &text);
	TASK_CHECK(n == -ENOENT);
	tsm_screen_selection_set_tracking(s, false);	/* repeat is a no-op */

	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 2, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "ABC", 3) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int alternate_screen_clears(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "MAIN");
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 3, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 4 && memcmp(text, "MAIN", 4) == 0);
	text = NULL;

	feed(v, "\x1b[?1049h");			/* enter alt: selection gone */
	n = copy_now(s, &text);
	TASK_CHECK(n == -ENOENT);

	/* tracking mode itself survived the switch */
	feed(v, "\x1b[HALT");
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 2, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 3 && memcmp(text, "ALT", 3) == 0);
	text = NULL;

	feed(v, "\x1b[?1049l");			/* leave alt: cleared again */
	n = copy_now(s, &text);
	TASK_CHECK(n == -ENOENT);

	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 3, 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 4 && memcmp(text, "MAIN", 4) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

/*
 * history_drag
 */

static int scrollback_survivors(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_set_max_sb(s, 10);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "ab\r\ncd");
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 1, 1);	/* ab and cd */

	feed(v, "\r\nef");			/* 'ab' scrolls into history */
	n = copy_now(s, &text);
	TASK_CHECK(n == 5 && memcmp(text, "ab\ncd", 5) == 0);
	text = NULL;

	tsm_screen_sb_up(s, 1);
	image(s, &p);
	TASK_CHECK(p.inv[0][0] && p.inv[0][1] &&
		   p.inv[1][0] && p.inv[1][1]);
	TASK_CHECK(!p.inv[2][0]);
	tsm_screen_sb_reset(s);
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int sb_trim_continue_drag(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_set_max_sb(s, 3);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "L0\r\nL1\r\nL2\r\nL3");	/* sb: L0, main: L1 L2 L3 */

	tsm_screen_sb_up(s, 1);			/* viewport L0 L1 L2 */
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 1, 2);
	tsm_screen_sb_reset(s);

	feed(v, "\r\nL4\r\nL5\r\nL6");		/* L0 is trimmed away */
	n = copy_now(s, &text);
	TASK_CHECK(n == 5 && memcmp(text, "L1\nL2", 5) == 0);
	text = NULL;

	/* anchor L0 is gone: the written target cell becomes the new start */
	tsm_screen_selection_target(s, 1, 0);	/* row L4, col 1 */
	n = copy_now(s, &text);
	TASK_CHECK(n == 1 && text[0] == '4');
	text = NULL;

	/* dragging again ranges from that new start over the current screen */
	tsm_screen_selection_target(s, 0, 2);
	n = copy_now(s, &text);
	TASK_CHECK(n == 6 && memcmp(text, "4\nL5\nL", 6) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int line_reuse_no_leak(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	char *text = NULL;
	int n;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "\x1b[2;1HZZ");			/* glyphs on the second row */
	tsm_screen_selection_start(s, 0, 1);
	tsm_screen_selection_target(s, 1, 1);

	/* deleting the row recycles that line object as the blank bottom
	 * row; its old selection identities must not leak to new content */
	feed(v, "\x1b[2;1H\x1b[M");
	image(s, &p);
	TASK_CHECK(inv_count(&p, 2) == 0);
	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);	/* no identity leaked */
	text = NULL;

	feed(v, "\x1b[3;1HQQ");
	image(s, &p);
	TASK_CHECK(!p.inv[2][0] && !p.inv[2][1]);
	n = copy_now(s, &text);
	TASK_CHECK(n == 0 && text != NULL);
	text = NULL;

	tsm_screen_selection_start(s, 0, 2);
	tsm_screen_selection_target(s, 1, 2);
	n = copy_now(s, &text);
	TASK_CHECK(n == 2 && memcmp(text, "QQ", 2) == 0);
	text = NULL;
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

static int draw_age_tracks_changes(void)
{
	struct tsm_screen *s;
	struct tsm_vte *v;
	struct picture p;
	tsm_age_t a1, a2, a3, a4;

	setup(&s, &v);
	tsm_screen_selection_set_tracking(s, true);
	feed(v, "ABC");
	a1 = tsm_screen_draw(s, record, &p);
	tsm_screen_selection_start(s, 0, 0);
	tsm_screen_selection_target(s, 2, 0);
	a2 = tsm_screen_draw(s, record, &p);
	TASK_CHECK(a2 > a1);			/* cache must see the change */

	a3 = tsm_screen_draw(s, record, &p);
	TASK_CHECK(a3 == a2);			/* unchanged draw keeps the age */

	tsm_screen_selection_reset(s);
	a4 = tsm_screen_draw(s, record, &p);
	TASK_CHECK(a4 > a3);
	tsm_vte_unref(v);
	tsm_screen_unref(s);
	return 0;
}

#define CASE(g, n) { .group = (g), .name = #n, .run = (n) }

const struct task_case task_cases[] = {
	CASE("glyph_moves", wide_ich_continuation),
	CASE("glyph_moves", wide_dch_continuation),
	CASE("glyph_moves", wide_moves_whole),
	CASE("glyph_moves", wide_edge_clip),
	CASE("glyph_moves", wide_resize_clip),
	CASE("glyph_moves", default_mode_wide_rules),

	CASE("fragment_copy", ich_insert_gap),
	CASE("fragment_copy", overwrite_drops_member),
	CASE("fragment_copy", written_space_selectable),
	CASE("fragment_copy", unwritten_start_swallow),
	CASE("fragment_copy", reverse_drag),
	CASE("fragment_copy", repeat_copy_stable),
	CASE("fragment_copy", word_tracking),
	CASE("fragment_copy", mode_toggle_and_default),
	CASE("fragment_copy", alternate_screen_clears),

	CASE("history_drag", scrollback_survivors),
	CASE("history_drag", sb_trim_continue_drag),
	CASE("history_drag", line_reuse_no_leak),
	CASE("history_drag", draw_age_tracks_changes),
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
