/*
 * libtsm - Screen Selections
 *
 * Copyright (c) 2011-2013 David Herrmann <dh.herrmann@gmail.com>
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files
 * (the "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * Screen Selections
 * If a running pty-client does not support mouse-tracking extensions, a
 * terminal can manually mark selected areas if it does mouse-tracking itself.
 * This tracking is slightly different than the integrated client-tracking:
 *
 * Initial state is no-selection. At any time selection_reset() can be called to
 * clear the selection and go back to initial state.
 * If the user presses a mouse-button, the terminal can calculate the selected
 * cell and call selection_start() to notify the terminal that the user started
 * the selection. While the mouse-button is held down, the terminal should call
 * selection_target() whenever a mouse-event occurs. This will tell the screen
 * layer to draw the selection from the initial start up to the last given
 * target.
 * Please note that the selection-start cannot be modified by the terminal
 * during a selection. Instead, the screen-layer automatically moves it along
 * with any scroll-operations or inserts/deletes. This also means, the terminal
 * must _not_ cache the start-position itself as it may change under the hood.
 * This selection takes also care of scrollback-buffer selections and correctly
 * moves selection state along.
 *
 * Please note that this is not the kind of selection that some PTY applications
 * support. If the client supports the mouse-protocol, then it can also control
 * a separate screen-selection which is always inside of the actual screen. This
 * is a totally different selection.
 *
 * Two selection models coexist:
 *   - the classic coordinate model (default): a continuous cell rectangle
 *     between two screen positions;
 *   - the glyph-following tracking model enabled through
 *     tsm_screen_selection_set_tracking(): the selection is a set of glyph
 *     identities that survives ICH/DCH edits, line edits and scrolling.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include "libtsm.h"
#include "libtsm-int.h"
#include "shl-llog.h"

#define LLOG_SUBSYSTEM "tsm-selection"

/*
 * Tracking selection helpers
 */

uint64_t track_new_id(struct tsm_screen *con)
{
	/* 0 is the "unwritten" identity and must never be handed out */
	if (!++con->track_next)
		++con->track_next;
	return con->track_next;
}

void track_clear(struct tsm_screen *con)
{
	free(con->track_members);
	con->track_members = NULL;
	con->track_count = 0;
	con->track_cap = 0;
	con->track_anchor.valid = false;
	con->track_anchor.id = 0;
	con->track_drag_valid = false;
}

static int track_grow(struct tsm_screen *con)
{
	struct sel_track *tmp;
	size_t cap;

	if (con->track_count < con->track_cap)
		return 0;

	cap = con->track_cap ? con->track_cap * 2 : 8;
	tmp = realloc(con->track_members, cap * sizeof(*tmp));
	if (!tmp)
		return -ENOMEM;

	con->track_members = tmp;
	con->track_cap = cap;
	return 0;
}

static void track_drop(struct tsm_screen *con, size_t idx)
{
	struct sel_track *m = &con->track_members[idx];

	if (con->track_anchor.valid && con->track_anchor.id == m->id)
		con->track_anchor.valid = false;

	con->track_members[idx] =
		con->track_members[con->track_count - 1];
	--con->track_count;
}

static void track_add(struct tsm_screen *con, struct line *line,
		      unsigned int x, uint64_t id)
{
	size_t i;

	if (track_grow(con))
		return;

	/* duplicates are harmless but useless */
	for (i = 0; i < con->track_count; ++i) {
		if (con->track_members[i].line == line &&
		    con->track_members[i].x == x)
			return;
	}

	con->track_members[con->track_count].line = line;
	con->track_members[con->track_count].x = x;
	con->track_members[con->track_count].id = id;
	++con->track_count;
}

void track_remove_at(struct tsm_screen *con, struct line *line,
		     unsigned int x)
{
	size_t i = 0;

	if (!con->track_count)
		return;

	while (i < con->track_count) {
		if (con->track_members[i].line == line &&
		    con->track_members[i].x == x)
			track_drop(con, i);
		else
			++i;
	}
}

void track_line_delete(struct tsm_screen *con, struct line *line,
		       unsigned int from, unsigned int num)
{
	size_t i = 0;

	while (i < con->track_count) {
		struct sel_track *m = &con->track_members[i];

		if (m->line != line) {
			++i;
		} else if (m->x >= from + num) {
			m->x -= num;
			++i;
		} else if (m->x >= from) {
			track_drop(con, i);
		} else {
			++i;
		}
	}
}

void track_line_insert(struct tsm_screen *con, struct line *line,
		       unsigned int from, unsigned int num,
		       unsigned int width)
{
	size_t i = 0;

	while (i < con->track_count) {
		struct sel_track *m = &con->track_members[i];

		if (m->line != line || m->x < from) {
			++i;
			continue;
		}

		m->x += num;
		if (m->x >= width)
			track_drop(con, i);
		else
			++i;
	}
}

void track_line_clip(struct tsm_screen *con, struct line *line,
		     unsigned int width)
{
	size_t i = 0;

	while (i < con->track_count) {
		if (con->track_members[i].line == line &&
		    con->track_members[i].x >= width)
			track_drop(con, i);
		else
			++i;
	}
}

void track_forget_line(struct tsm_screen *con, struct line *line)
{
	size_t i = 0;

	while (i < con->track_count) {
		if (con->track_members[i].line == line)
			track_drop(con, i);
		else
			++i;
	}
}

bool track_is_selected(struct tsm_screen *con, struct line *line,
		       unsigned int x)
{
	size_t i;

	if (!con->sel_tracking || !con->sel_active)
		return false;

	for (i = 0; i < con->track_count; ++i) {
		if (con->track_members[i].line == line &&
		    con->track_members[i].x == x)
			return true;
	}

	return false;
}

/*
 * Classic coordinate based selection
 */

static void selection_set(struct tsm_screen *con, struct selection_pos *sel,
			  unsigned int x, unsigned int y)
{
	struct line *pos;

	sel->line = NULL;
	pos = con->sb_pos;

	while (y && pos) {
		--y;
		pos = pos->next;
	}

	if (pos)
		sel->line = pos;

	sel->x = x;
	sel->y = y;
}

static void word_select(struct tsm_screen *con,
			unsigned int posx,
			unsigned int posy)
{
	int start, end;
	struct line *line;

	selection_set(con, &con->sel_start, posx, posy);

	if (con->sel_start.line)
		line = con->sel_start.line;
	else
	 	line = con->lines[con->sel_start.y];

	if (!line || line->cells[posx].ch == ' ')
		return;

	for (start = posx; start >= 0; start--) {
		if (line->cells[start].ch == ' ') {
			start++;
			break;
		}
	}
	if (start < 0)
		start = 0;

	for (end = posx; end < line->size; end++) {
		if (line->cells[end].ch == ' ' || line->cells[end].ch == '\n' ||
		    line->cells[end].ch == '\0') {
			end--;
			break;
		}
	}
	con->sel_start.x = start;
	selection_set(con, &con->sel_end, end, posy);
	con->sel_active = true;
}

SHL_EXPORT
void tsm_screen_selection_set_tracking(struct tsm_screen *con, bool enabled)
{
	if (!con)
		return;

	/* repeating the active mode must not disturb the selection */
	if (con->sel_tracking == enabled)
		return;

	con->sel_tracking = enabled;

	screen_inc_age(con);
	/* TODO: more sophisticated ageing */
	con->age = con->age_cnt;

	con->sel_active = false;
	memset(&con->sel_start, 0, sizeof(con->sel_start));
	memset(&con->sel_end, 0, sizeof(con->sel_end));
	track_clear(con);
}

SHL_EXPORT
void tsm_screen_selection_reset(struct tsm_screen *con)
{
	if (!con)
		return;

	screen_inc_age(con);
	/* TODO: more sophisticated ageing */
	con->age = con->age_cnt;

	con->sel_active = false;
	if (con->sel_tracking)
		track_clear(con);
}

/*
 * Tracking selection implementation
 */

/* resolve a viewport row (0 = topmost row of the current scrollback view) to
 * its line object */
static struct line *viewport_line(struct tsm_screen *con, unsigned int y)
{
	struct line *pos = con->sb_pos;

	while (y && pos) {
		--y;
		pos = pos->next;
	}

	if (pos)
		return pos;

	return con->lines[y];
}

/* normalize a cell position to the leading cell of its glyph */
static unsigned int glyph_lead(struct line *line, unsigned int x)
{
	if (x > 0 && line->cells[x].width == 0 &&
	    line->cells[x - 1].width == 2)
		return x - 1;

	return x;
}

static bool line_is_main(struct tsm_screen *con, struct line *line)
{
	unsigned int i;
	struct line **table;

	table = (con->flags & TSM_SCREEN_ALTERNATE) ? con->lines
						    : con->main_lines;
	for (i = 0; i < con->line_num; ++i) {
		if (table[i] == line)
			return true;
	}

	return false;
}

static int line_index(struct tsm_screen *con, struct line *line)
{
	unsigned int i;
	struct line **table;

	table = (con->flags & TSM_SCREEN_ALTERNATE) ? con->lines
						    : con->main_lines;
	for (i = 0; i < con->line_num; ++i) {
		if (table[i] == line)
			return (int)i;
	}

	return -1;
}

/* order lines from oldest scrollback to newest main-screen row */
static int line_cmp(struct tsm_screen *con, struct line *a, struct line *b)
{
	bool a_sb, b_sb;
	int ai, bi;

	if (a == b)
		return 0;

	a_sb = !line_is_main(con, a);
	b_sb = !line_is_main(con, b);

	if (a_sb && b_sb)
		return a->sb_id < b->sb_id ? -1 : 1;
	if (a_sb)
		return -1;
	if (b_sb)
		return 1;

	ai = line_index(con, a);
	bi = line_index(con, b);
	if (ai == bi)
		return 0;

	return ai < bi ? -1 : 1;
}

static struct line *line_next(struct tsm_screen *con, struct line *line)
{
	int idx;

	if (!line_is_main(con, line)) {
		if (line->next)
			return line->next;
		return (con->flags & TSM_SCREEN_ALTERNATE) ? NULL
							   : con->main_lines[0];
	}

	idx = line_index(con, line);
	if (idx < 0 || idx + 1 >= (int)con->line_num)
		return NULL;

	return (con->flags & TSM_SCREEN_ALTERNATE) ?
		       con->lines[idx + 1] :
		       con->main_lines[idx + 1];
}

static struct line *line_prev(struct tsm_screen *con, struct line *line)
{
	int idx;

	if (!line_is_main(con, line))
		return line->prev;

	idx = line_index(con, line);
	if (idx > 0) {
		return (con->flags & TSM_SCREEN_ALTERNATE) ?
			       con->lines[idx - 1] :
			       con->main_lines[idx - 1];
	}

	return (con->flags & TSM_SCREEN_ALTERNATE) ? NULL : con->sb_last;
}

static struct sel_track *track_find_anchor(struct tsm_screen *con)
{
	size_t i;

	if (!con->track_anchor.valid)
		return NULL;

	for (i = 0; i < con->track_count; ++i) {
		if (con->track_members[i].id == con->track_anchor.id)
			return &con->track_members[i];
	}

	return NULL;
}

/* rebuild the member set as every written glyph in the inclusive range
 * between the anchor glyph and the target position */
static void track_reselect(struct tsm_screen *con,
			   struct sel_track *anchor,
			   struct line *tline, unsigned int tx)
{
	struct line *cur, *end;
	int dir;
	unsigned int c0, c1, x;

	con->track_count = 0;

	if (line_cmp(con, anchor->line, tline) <= 0) {
		cur = anchor->line;
		end = tline;
		dir = 1;
	} else {
		cur = tline;
		end = anchor->line;
		dir = -1;
	}

	while (cur) {
		c0 = 0;
		c1 = con->size_x - 1;

		if (cur == anchor->line) {
			if (cur == tline) {
				c0 = anchor->x < tx ? anchor->x : tx;
				c1 = anchor->x > tx ? anchor->x : tx;
			} else {
				c0 = anchor->x;
			}
		}
		if (cur == tline && cur != anchor->line)
			c1 = tx;

		if (c1 >= cur->size)
			c1 = cur->size - 1;
		if (c0 < cur->size) {
			for (x = c0; x <= c1; ++x) {
				if (cur->cells[x].ch && cur->cells[x].width)
					track_add(con, cur, x,
						  cur->cells[x].track);
			}
		}

		if (cur == end)
			break;

		cur = dir > 0 ? line_next(con, cur) : line_prev(con, cur);
	}
}

static void tracking_start(struct tsm_screen *con,
			   unsigned int posx, unsigned int posy)
{
	struct line *line;

	track_clear(con);
	con->sel_active = true;

	line = viewport_line(con, posy);
	if (!line || posx >= line->size)
		return;

	/* a press on a continuation cell belongs to the wide glyph's lead */
	posx = glyph_lead(line, posx);
	if (!line->cells[posx].ch)
		return;

	if (!line->cells[posx].track)
		return;

	con->track_anchor.valid = true;
	con->track_anchor.id = line->cells[posx].track;
	con->track_drag_valid = true;
	track_add(con, line, posx, line->cells[posx].track);
}

static void tracking_target(struct tsm_screen *con,
			    unsigned int posx, unsigned int posy)
{
	struct line *tline;
	struct sel_track *anchor;
	unsigned int tx;

	/* an unwritten start swallows every target until the next start */
	if (!con->track_drag_valid)
		return;

	tline = viewport_line(con, posy);
	if (!tline || posx >= tline->size)
		return;

	anchor = track_find_anchor(con);
	if (!anchor) {
		/* the original start glyph is gone: the target becomes the
		 * new start */
		con->track_count = 0;
		if (!tline->cells[posx].ch) {
			con->track_anchor.valid = false;
			return;
		}

		tx = glyph_lead(tline, posx);
		con->track_anchor.valid = true;
		con->track_anchor.id = tline->cells[tx].track;
		track_add(con, tline, tx, tline->cells[tx].track);
		return;
	}

	/* a target on a continuation cell means the whole wide glyph */
	tx = glyph_lead(tline, posx);

	track_reselect(con, anchor, tline, tx);
}

static void tracking_word(struct tsm_screen *con,
			  unsigned int posx, unsigned int posy)
{
	int start, end;
	struct line *line;
	unsigned int x;

	con->sel_active = true;
	track_clear(con);

	line = viewport_line(con, posy);
	if (!line || posx >= line->size)
		return;

	/* keep the exact word-boundary rules of the classic implementation */
	if (line->cells[posx].ch == ' ')
		return;

	for (start = posx; start >= 0; --start) {
		if (line->cells[start].ch == ' ') {
			++start;
			break;
		}
	}
	if (start < 0)
		start = 0;

	for (end = posx; end < line->size; ++end) {
		if (line->cells[end].ch == ' ' ||
		    line->cells[end].ch == '\n' ||
		    line->cells[end].ch == '\0') {
			--end;
			break;
		}
	}
	if (end >= line->size)
		end = line->size - 1;

	/* convert the coordinate range into whole-glyph members */
	start = glyph_lead(line, start);
	if (line->cells[end].width == 0)
		end = glyph_lead(line, end);

	if (end < start)
		return;

	con->track_anchor.valid = true;
	con->track_anchor.id = line->cells[start].track;
	con->track_drag_valid = true;

	for (x = start; x <= (unsigned int)end; ++x) {
		if (line->cells[x].ch && line->cells[x].width)
			track_add(con, line, x, line->cells[x].track);
	}
}

SHL_EXPORT
void tsm_screen_selection_start(struct tsm_screen *con,
				unsigned int posx,
				unsigned int posy)
{
	if (!con)
		return;

	screen_inc_age(con);
	/* TODO: more sophisticated ageing */
	con->age = con->age_cnt;

	if (con->sel_tracking) {
		tracking_start(con, posx, posy);
		return;
	}

	con->sel_active = true;
	selection_set(con, &con->sel_start, posx, posy);
	memcpy(&con->sel_end, &con->sel_start, sizeof(con->sel_end));
}

SHL_EXPORT
void tsm_screen_selection_target(struct tsm_screen *con,
				 unsigned int posx,
				 unsigned int posy)
{
	if (!con || !con->sel_active)
		return;

	screen_inc_age(con);
	/* TODO: more sophisticated ageing */
	con->age = con->age_cnt;

	if (con->sel_tracking) {
		tracking_target(con, posx, posy);
		return;
	}

	selection_set(con, &con->sel_end, posx, posy);
}

SHL_EXPORT
void tsm_screen_selection_word(struct tsm_screen *con,
			       unsigned int posx,
			       unsigned int posy)
{
	if (!con)
		return;

	screen_inc_age(con);
	/* TODO: more sophisticated ageing */
	con->age = con->age_cnt;

	if (con->sel_tracking) {
		tracking_word(con, posx, posy);
		return;
	}

	word_select(con, posx, posy);
}

/*
 * Classic copy implementation
 */

/* calculates the line length from the beginning to the last non zero character */
static unsigned int calc_line_len(struct line *line)
{
	unsigned int line_len = 0;
	int i;

	for (i = 0; i < line->size; i++) {
		if (line->cells[i].ch != 0) {
			line_len = i + 1;
		}
	}

	return line_len;
}

/* TODO: tsm_ucs4_to_utf8 expects UCS4 characters, but a cell contains a
 * tsm-symbol (which can contain multiple UCS4 chars). Fix this when introducing
 * support for combining characters. */
static unsigned int copy_line(struct line *line, char *buf,
			      unsigned int start, unsigned int len)
{
	unsigned int i, end;
	char *pos = buf;
	int line_len;

	line_len = calc_line_len(line);
	if (start > line_len) {
		return 0;
	}

	end = start + len;

	if (end > line_len) {
		end = line_len;
	}

	for (i = start; i < line->size && i < end; ++i) {
		if (i < line->size || !line->cells[i].ch)
			pos += tsm_ucs4_to_utf8(line->cells[i].ch, pos);
		else
			pos += tsm_ucs4_to_utf8(' ', pos);
	}

	pos += tsm_ucs4_to_utf8('\n', pos);

	return pos - buf;
}

static void swap_selections(struct selection_pos **a, struct selection_pos **b)
{
	struct selection_pos *c;

	c  = *a;
	*a = *b;
	*b = c;
}

/*
 * Normalize a selection
 *
 * Start must always point to the top left and end to the bottom right cell
 */
static void norm_selection(struct tsm_screen *con, struct selection_pos **start, struct selection_pos **end)
{
	struct line *iter;

	if ((*end)->line == NULL && (*end)->y == SELECTION_TOP) {
		swap_selections(start, end);

		return;
	}

	if ((*start)->line && (*end)->line) {
		/* single line selection */
		if ((*start)->line == (*end)->line) {
			if ((*start)->x > (*end)->x) {
				swap_selections(start, end);
			}

			return;
		}

		/*
		 * multi line selection
		 *
		 * search from end->line to con->sb_last
		 * if we find start->line on the way we
		 * need to change start and end
		*/
		iter = (*end)->line;
		while (iter && iter != con->sb_last) {
			if (iter == (*start)->line) {
				swap_selections(start, end);
			}

			iter = iter->next;
		}

		return;
	}

	/* end is in scroll back buffer and start on screen */
	if (!(*start)->line && (*end)->line) {
		swap_selections(start, end);
		return;
	}

	/* reorder one-line selection if selection was created right to left */
	if ((*start)->y == (*end)->y) {
		if ((*start)->x > (*end)->x) {
			swap_selections(start, end);
		}

		return;
	}

	/* reorder multi-line selection if selection was created bottom to top */
	if ((*start)->y > (*end)->y) {
		swap_selections(start, end);
	}
}

/*
 * Counts the lines a normalized selection selects on the scroll back buffer
 *
 * Does not count the lines selected on the screen
 */
static int selection_count_lines_sb(struct tsm_screen *con, struct selection_pos *start, struct selection_pos *end)
{
	struct line *iter;
	int count = 0;

	/* Single line selection */
	if (start->line && (start->line == end->line)) {
		return 1;
	}

	iter = start->line;
	while (iter) {
		count++;

		if (iter == con->sb_last) {
			break;
		}

		iter = iter->next;
	}

	return count;
}

/*
 * Counts the lines a normalized selection selects on the screen
 *
 * Does not count lines selected in the scroll back buffer
 */
static int selection_count_lines(struct selection_pos *start, struct selection_pos *end)
{
	/* Selection only spans lines of the scroll back buffer */
	if (start->line && end->line) {
		return 0;
	}

	return end->y - start->y + 1;
}

/*
 * Calculate the number of selected cells in a line
 */
static int calc_selection_line_len_sb(struct tsm_screen *con, struct selection_pos *start, struct selection_pos *end, struct line *line)
{
	/* one-line selection */
	if (start->line == end->line) {
		return end->x - start->x + 1;
	}

	/* first line of a multi-line selection */
	if (line == start->line) {
		return con->size_x - start->x;
	}

	/* last line of a multi-line selection */
	if (line == end->line) {
		return end->x + 1;
	}

	/* every other selection */
	return con->size_x;
}

/*
 * Calculate the number of selected cells in a line
 */
static int calc_selection_line_len(struct tsm_screen *con, struct selection_pos *start, struct selection_pos *end, int line_num)
{
	if (!start->line) {
		/* one-line selection */
		if (start->y == end->y) {
			return end->x - start->x + 1;
		}

		/* first line of a multi-line selection */
		if (line_num == start->y) {
			return con->size_x - start->x;
		}
	}

	/* last line of a multi-line selection */
	if (line_num == end->y) {
		return end->x + 1;
	}

	/* every other selection */
	return con->size_x;
}

/*
 * Calculate the maximum needed space for the number of lines given
 */
static unsigned int calc_line_copy_buffer(struct tsm_screen *con, unsigned int num_lines)
{
	// 4 is the max size of a Unicode character
	return con->size_x * num_lines * 4 + 1;
}

/*
 * Copy all selected lines from the scroll back buffer
 */
static int copy_lines_sb(struct tsm_screen *con, struct selection_pos *start, struct selection_pos *end, char *buf, int pos)
{
	struct line *iter;
	int line_x, line_len;

	if (!start->line) {
		return pos;
	}

	iter = start->line;
	while (iter) {
		line_x = 0;
		if (iter == start->line) {
			line_x = start->x;
		}

		line_len = calc_selection_line_len_sb(con, start, end, iter);
		pos += copy_line(iter, &(buf[pos]), line_x, line_len);

		if (iter == con->sb_last || iter == end->line) {
			break;
		}

		iter = iter->next;
	}

	return pos;
}

/*
 * Copy all selected lines from the regular screen
 */
static int copy_lines(struct tsm_screen *con, struct selection_pos *start, struct selection_pos *end, char *buf, int pos)
{
	int line_len, line_x, i;

	/* selection is scroll back buffer only */
	if (end->line) {
		return pos;
	}

	for (i = start->y; i <= end->y; i++) {
		line_len = calc_selection_line_len(con, start, end, i);

		line_x = 0;
		if (!start->line && i == start->y) {
			line_x = start->x;
		}

		pos += copy_line(con->lines[i], &(buf[pos]), line_x, line_len);
	}

	return pos;
}

struct track_order {
	struct line *line;
	unsigned int x;
	uint64_t id;
};

static int track_order_cmp(struct tsm_screen *con,
			   const struct track_order *a,
			   const struct track_order *b)
{
	int c;

	c = line_cmp(con, a->line, b->line);
	if (c)
		return c;

	return a->x < b->x ? -1 : a->x > b->x ? 1 : 0;
}

static void track_order_sort(struct tsm_screen *con,
			     struct track_order *a, size_t n)
{
	/* iterative quicksort with insertion-sort tails; the member set is
	 * usually far smaller than the whole grid */
	struct { size_t lo, hi; } stack[64];
	size_t sp = 0, lo, hi, i, j, pivot;
	struct track_order tmp, pv;

	if (n < 2)
		return;

	stack[sp++] = (typeof(stack[0])){ 0, n - 1 };
	while (sp) {
		--sp;
		lo = stack[sp].lo;
		hi = stack[sp].hi;
		if (hi - lo < 8)
			continue;

		pivot = lo + (hi - lo) / 2;
		pv = a[pivot];
		i = lo;
		j = hi;
		while (i <= j) {
			while (track_order_cmp(con, &a[i], &pv) < 0)
				++i;
			while (track_order_cmp(con, &a[j], &pv) > 0)
				--j;
			if (i <= j) {
				tmp = a[i];
				a[i] = a[j];
				a[j] = tmp;
				++i;
				--j;
			}
		}

		if (j > lo && sp < sizeof(stack) / sizeof(*stack))
			stack[sp++] = (typeof(stack[0])){ lo, j };
		if (i < hi && sp < sizeof(stack) / sizeof(*stack))
			stack[sp++] = (typeof(stack[0])){ i, hi };
	}

	for (i = 1; i < n; ++i) {
		tmp = a[i];
		j = i;
		while (j > 0 && track_order_cmp(con, &a[j - 1], &tmp) > 0) {
			a[j] = a[j - 1];
			--j;
		}
		a[j] = tmp;
	}
}

static int tracking_copy(struct tsm_screen *con, char **out)
{
	struct track_order *order;
	size_t i, n;
	int pos = 0;
	size_t need;
	char *buf;
	struct line *prev_line = NULL;

	/* at most 4 UTF-8 bytes per glyph plus one LF per contributing line */
	need = con->track_count * 5 + 1;
	buf = malloc(need);
	order = malloc(con->track_count * sizeof(*order));
	if (!buf || !order) {
		free(buf);
		free(order);
		return -ENOMEM;
	}

	/* sort a private copy so reading the selection never changes state */
	n = 0;
	for (i = 0; i < con->track_count; ++i) {
		order[n] = (struct track_order){
			.line = con->track_members[i].line,
			.x = con->track_members[i].x,
			.id = con->track_members[i].id,
		};
		++n;
	}
	track_order_sort(con, order, n);

	for (i = 0; i < n; ++i) {
		struct line *line = order[i].line;
		unsigned int x = order[i].x;

		/* skip a member whose glyph was replaced since it was marked */
		if (x >= line->size || !line->cells[x].ch ||
		    line->cells[x].track != order[i].id)
			continue;

		if (prev_line && prev_line != line)
			buf[pos++] = '\n';
		prev_line = line;

		pos += tsm_ucs4_to_utf8(line->cells[x].ch, buf + pos);
	}

	free(order);
	buf[pos] = '\0';
	*out = buf;
	return pos;
}

SHL_EXPORT
int tsm_screen_selection_copy(struct tsm_screen *con, char **out)
{
	struct selection_pos *start, *end;
	struct selection_pos start_copy, end_copy;
	int buf_size = 0;
	int pos = 0;
	int total_lines;

	if (!con || !out) {
		return -EINVAL;
	}

	if (!con->sel_active) {
		return -ENOENT;
	}

	if (con->sel_tracking) {
		if (!con->track_count) {
			*out = strdup("");
			return *out ? 0 : -ENOMEM;
		}

		return tracking_copy(con, out);
	}

	/*
	 * copy the selection start and end so we can modify it without affecting
	 * the screen in any way
	 */
	memcpy(&start_copy, &con->sel_start, sizeof(con->sel_start));
	memcpy(&end_copy, &con->sel_end, sizeof(con->sel_end));
	start = &start_copy;
	end   = &end_copy;

	/* invalid selection */
	if (start->y == SELECTION_TOP && start->line == NULL &&
		end->y == SELECTION_TOP && end->line == NULL) {
		*out = strdup("");
		return 0;
	}

	norm_selection(con, &start, &end);

	if (start->line == NULL && start->y == SELECTION_TOP) {
		if (con->sb_first != NULL) {
			start->line = con->sb_first;
			start->x = 0;
		} else {
			start->y = 0;
			start->x = 0;
		}
	}

	total_lines =  selection_count_lines_sb(con, start, end);
	total_lines += selection_count_lines(start, end);
	buf_size = calc_line_copy_buffer(con, total_lines);

	*out = calloc(buf_size, 1);
	if (!*out) {
		return -ENOMEM;
	}

	pos = copy_lines_sb(con, start, end, *out, pos);
	pos = copy_lines(con, start, end, *out, pos);

	/* remove last line break */
	if (pos > 0) {
		(*out)[--pos] = '\0';
	}

	return pos;
}
