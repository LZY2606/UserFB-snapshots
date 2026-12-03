/*
 * Tracking selection state example
 *
 * A self-contained demonstration of the optional glyph-following selection
 * mode of libtsm. No shell, PTY or UI toolkit is involved: a VTE instance
 * feeds UTF-8 text and control sequences into a screen, the public
 * selection APIs mark glyphs, and a draw callback reports which cells are
 * currently highlighted.
 *
 * Build (from the repository root):
 *   cc -std=gnu99 -D_GNU_SOURCE -I src/tsm -I src/shared -I external \
 *      -I external/wcwidth examples/tracking_selection.c \
 *      .task-build/tsm-screen.o (plus the other .task-build objects) \
 *      -o tracking-example
 * or compile the library sources directly as task_support/build.sh does.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libtsm.h"

#define SCREEN_W 12
#define SCREEN_H 4

static void write_cb(struct tsm_vte *vte, const char *u8, size_t len,
		     void *data)
{
	(void)vte;
	(void)u8;
	(void)len;
	(void)data;
}

static void feed(struct tsm_vte *vte, const char *s)
{
	tsm_vte_input(vte, s, strlen(s));
}

struct highlight_list {
	struct {
		unsigned int x;
		unsigned int y;
		uint32_t ch;
		unsigned int width;
	} items[SCREEN_W * SCREEN_H];
	size_t count;
};

/* one draw pass collects every inverse cell, the same data a terminal
 * client uses to paint the selection */
static int draw_collect(struct tsm_screen *con, uint64_t id,
			const uint32_t *ch, size_t len, unsigned int width,
			unsigned int x, unsigned int y,
			const struct tsm_screen_attr *attr, tsm_age_t age,
			void *data)
{
	struct highlight_list *list = data;

	(void)con;
	(void)id;
	(void)len;
	(void)age;

	if (!attr->inverse || list->count >= SCREEN_W * SCREEN_H)
		return 0;

	list->items[list->count].x = x;
	list->items[list->count].y = y;
	list->items[list->count].ch = ch ? *ch : 0;
	list->items[list->count].width = width;
	++list->count;
	return 0;
}

static void print_highlighted(struct tsm_screen *con, const char *label)
{
	struct highlight_list list;
	size_t i;

	memset(&list, 0, sizeof(list));
	tsm_screen_draw(con, draw_collect, &list);

	printf("[%s] highlighted cells:", label);
	if (!list.count)
		printf(" none");
	for (i = 0; i < list.count; ++i) {
		printf(" (row %u, col %u, U+%04X, width %u)",
		       list.items[i].y, list.items[i].x,
		       list.items[i].ch, list.items[i].width);
	}
	printf("\n");
}

static void print_copy(struct tsm_screen *con, const char *label)
{
	char *text = NULL;
	int n;

	n = tsm_screen_selection_copy(con, &text);
	if (n > 0)
		printf("[%s] copy %d bytes: \"%s\"\n", label, n, text);
	else if (n == 0)
		printf("[%s] copy 0 bytes (free-able empty buffer at %p)\n",
		       label, (void *)text);
	else
		printf("[%s] no active selection (err %d)\n", label, n);
	free(text);
}

int main(void)
{
	struct tsm_screen *con = NULL;
	struct tsm_vte *vte = NULL;
	int ret;

	ret = tsm_screen_new(&con, NULL, NULL);
	if (ret)
		goto out;
	if (tsm_screen_resize(con, SCREEN_W, SCREEN_H))
		goto out;
	if (tsm_vte_new(&vte, con, write_cb, NULL, NULL, NULL))
		goto out;
	tsm_screen_set_flags(con, TSM_SCREEN_HIDE_CURSOR);
	tsm_screen_set_max_sb(con, 8);

	/* opt into glyph-following selections */
	tsm_screen_selection_set_tracking(con, true);

	/* "A中BCDE": the CJK glyph occupies two physical columns, so
	 * A=col0, 中=col1-2, B=col3, C=col4, D=col5, E=col6 */
	feed(vte, "A\xe4\xb8\xad" "BCDE");
	puts("screen row 0: A 中 B C D E _ _ _ _ _ _");

	/* select B C D */
	tsm_screen_selection_start(con, 3, 0);
	tsm_screen_selection_target(con, 5, 0);
	print_copy(con, "initial BCD");
	print_highlighted(con, "initial BCD");

	/* ICH: two blank columns before C; BCD keep their identities and
	 * move together with their highlight */
	feed(vte, "\x1b[1;5H\x1b[2@");
	print_copy(con, "two blanks inserted before C");
	print_highlighted(con, "two blanks inserted before C");

	/* fill the fresh blanks; the new glyphs stay outside the selection */
	feed(vte, "\x1b[1;5Hxy");
	print_copy(con, "x and y written into the gap");
	print_highlighted(con, "x and y written into the gap");

	/* C moved to col 6; overwrite it, only B and D survive */
	feed(vte, "\x1b[1;7HZ");
	print_copy(con, "C overwritten by Z");
	print_highlighted(con, "C overwritten by Z");

	/* a fresh drag from B to Z may now include the new x and y */
	tsm_screen_selection_start(con, 3, 0);
	tsm_screen_selection_target(con, 6, 0);
	print_copy(con, "fresh drag B..Z");
	print_highlighted(con, "fresh drag B..Z");

	/* fill the screen so the original row scrolls into the history */
	tsm_screen_selection_reset(con);
	feed(vte, "\r\nL1\r\nL2\r\nL3\r\nL4");

	/* look at the history and select A and the surviving wide glyph */
	tsm_screen_sb_up(con, 2);
	tsm_screen_selection_start(con, 0, 0);	/* A */
	tsm_screen_selection_target(con, 2, 0);	/* through 中 */
	print_copy(con, "history row A and 中");
	print_highlighted(con, "history row A and 中");
	tsm_screen_sb_reset(con);

	/* switching the mode off and on clears selection and the anchor but
	 * leaves tracking enabled afterwards */
	tsm_screen_selection_set_tracking(con, false);
	tsm_screen_selection_set_tracking(con, true);
	print_copy(con, "after toggling the mode");

out:
	if (vte)
		tsm_vte_unref(vte);
	if (con)
		tsm_screen_unref(con);
	return ret ? 1 : 0;
}
