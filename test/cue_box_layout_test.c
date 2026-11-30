/**
 * Tests for webvtt_layout_cue_boxes(): box layout for regular
 * (non-region) cues over a caller-supplied viewport, using cues produced
 * by the real parser and a fixed measurement callback. All expected
 * coordinates are hand-computed from the layout rules.
 */
#include <webvtt/parser.h>
#include <webvtt/layout.h>
#include "task_support/check.h"
#include <string.h>

#define MAX_CUES 16

struct cue_list {
  webvtt_cue *items[MAX_CUES];
  webvtt_uint count;
};

static void WEBVTT_CALLBACK collect_cue( void *userdata, webvtt_cue *cue )
{
  struct cue_list *list = (struct cue_list *)userdata;
  if( list->count < MAX_CUES ) {
    list->items[list->count++] = cue; /* keeps the parser's reference */
  } else {
    webvtt_release_cue( &cue );
  }
}

static int WEBVTT_CALLBACK ignore_error( void *userdata, webvtt_uint line,
                                         webvtt_uint col, webvtt_error error )
{
  (void)userdata;
  (void)line;
  (void)col;
  (void)error;
  return 0;
}

static int parse_cues( const char *text, struct cue_list *list )
{
  webvtt_parser parser = 0;
  int ok;
  list->count = 0;
  if( WEBVTT_FAILED( webvtt_create_parser( collect_cue, ignore_error,
                                           list, &parser ) ) ) {
    return 0;
  }
  ok = !WEBVTT_FAILED( webvtt_parse_chunk( parser, text,
                                           (webvtt_uint)strlen( text ) ) )
    && !WEBVTT_FAILED( webvtt_finish_parsing( parser ) );
  webvtt_delete_parser( parser );
  return ok;
}

static void release_cues( struct cue_list *list )
{
  webvtt_uint i;
  for( i = 0; i < list->count; ++i ) {
    webvtt_release_cue( &list->items[i] );
  }
  list->count = 0;
}

/**
 * Fixed fake shaper: the box always uses half of the allowed inline
 * length, is two lines tall (block size 20) and advances 10 per line.
 */
static int WEBVTT_CALLBACK fixed_measure( void *userdata,
                                          const webvtt_cue *cue,
                                          webvtt_vertical_type writing,
                                          double max_inline,
                                          webvtt_box_metrics *metrics )
{
  (void)userdata;
  (void)cue;
  (void)writing;
  metrics->inline_size = max_inline * 0.5;
  metrics->block_size = 20.0;
  metrics->line_step = 10.0;
  return 0;
}

/* Same as fixed_measure, but the cue with id "huge" is taller than the
   viewport block axis. */
static int WEBVTT_CALLBACK huge_measure( void *userdata,
                                         const webvtt_cue *cue,
                                         webvtt_vertical_type writing,
                                         double max_inline,
                                         webvtt_box_metrics *metrics )
{
  const char *id = webvtt_string_text( &cue->id );
  fixed_measure( userdata, cue, writing, max_inline, metrics );
  if( id && !strcmp( id, "huge" ) ) {
    metrics->block_size = 400.0;
  }
  return 0;
}

static int box_is( const webvtt_cue_box *box,
                   double x, double y, double w, double h )
{
  return box->placed && box->x == x && box->y == y
      && box->w == w && box->h == h;
}

static int boxes_equal( const webvtt_cue_box *a, const webvtt_cue_box *b,
                        webvtt_uint count )
{
  webvtt_uint i;
  for( i = 0; i < count; ++i ) {
    if( a[i].cue != b[i].cue || a[i].placed != b[i].placed
        || a[i].x != b[i].x || a[i].y != b[i].y
        || a[i].w != b[i].w || a[i].h != b[i].h ) {
      return 0;
    }
  }
  return 1;
}

static webvtt_status layout( struct cue_list *list, webvtt_timestamp time,
                             double vx, double vy, double vw, double vh,
                             webvtt_measure_box_fn measure,
                             webvtt_cue_box *boxes, webvtt_uint *count )
{
  return webvtt_layout_cue_boxes( (const webvtt_cue *const *)list->items,
                                  list->count, time, vx, vy, vw, vh,
                                  measure, 0, boxes, count );
}

/**
 * Main fixture: horizontal auto / line:0 / line:-1 cues share the screen
 * with a vertical-lr percentage-line cue and a vertical-rl negative-line
 * cue. The line:-1 cue ends at 3s, before the others.
 */
static const char mixed_vtt[] =
  "WEBVTT\r\n\r\n"
  "00:01.000 --> 00:05.000\r\n"
  "auto horizontal\r\n\r\n"
  "00:01.000 --> 00:05.000 line:0 size:50%\r\n"
  "top row\r\n\r\n"
  "00:01.000 --> 00:03.000 line:-1\r\n"
  "bottom row\r\n\r\n"
  "00:01.000 --> 00:05.000 vertical:lr line:50% position:25% align:start size:60%\r\n"
  "left column\r\n\r\n"
  "00:01.000 --> 00:05.000 vertical:rl line:-2\r\n"
  "right column\r\n\r\n";

/* Viewport is always 400x300 at (0,0) unless noted; line step 10,
   box block size 20, inline size = half of the allowed inline length. */

static int case_mixed_writing_modes( void )
{
  struct cue_list list;
  webvtt_cue_box boxes[8];
  webvtt_uint count = 8;
  TASK_CHECK( parse_cues( mixed_vtt, &list ) );
  TASK_CHECK( list.count == 5 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 5 );
  /* auto horizontal: bottom slot taken by the explicit line:-1 cue, so it
     searches towards the midpoint and lands two steps up (edge contact). */
  TASK_CHECK( box_is( &boxes[0], 100, 260, 200, 20 ) );
  /* line:0, size:50% -> inline 100, middle of anchor 200 -> x 150. */
  TASK_CHECK( box_is( &boxes[1], 150, 0, 100, 20 ) );
  /* line:-1 -> block end flush with the viewport bottom. */
  TASK_CHECK( box_is( &boxes[2], 100, 280, 200, 20 ) );
  /* vertical:lr, line:50% -> block start (400-20)*0.5 = 190 on x;
     position:25% align:start -> y 75, inline (300*0.6)/2 = 90. */
  TASK_CHECK( box_is( &boxes[3], 190, 75, 20, 90 ) );
  /* vertical:rl, line:-2 -> block start 400-10-20 = 370 from the right,
     i.e. x 10; middle of anchor 150 -> y 75, inline 150. */
  TASK_CHECK( box_is( &boxes[4], 10, 75, 20, 150 ) );
  release_cues( &list );
  return 0;
}

static int case_auto_stacks_from_end( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "00:01.000 --> 00:05.000\r\n"
    "first auto\r\n\r\n"
    "00:01.000 --> 00:05.000\r\n"
    "second auto\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[4];
  webvtt_uint count = 4;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 2 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 2 );
  /* First auto cue takes the bottom slot; the second stacks inwards. */
  TASK_CHECK( box_is( &boxes[0], 100, 280, 200, 20 ) );
  TASK_CHECK( box_is( &boxes[1], 100, 260, 200, 20 ) );
  release_cues( &list );
  return 0;
}

static int case_size_position_align( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "00:01.000 --> 00:05.000 line:0 position:100% align:end\r\n"
    "right\r\n\r\n"
    "00:01.000 --> 00:05.000 line:1 position:0% align:start\r\n"
    "left\r\n\r\n"
    "00:01.000 --> 00:05.000 line:3 position:50% align:right size:50%\r\n"
    "right alias\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[4];
  webvtt_uint count = 4;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 3 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 3 );
  /* align:end puts the box end on the anchor: 400-200 = 200. */
  TASK_CHECK( box_is( &boxes[0], 200, 0, 200, 20 ) );
  /* align:start puts the box start on the anchor 0. */
  TASK_CHECK( box_is( &boxes[1], 0, 10, 200, 20 ) );
  /* align:right behaves like end; size:50% -> inline 100. */
  TASK_CHECK( box_is( &boxes[2], 100, 30, 100, 20 ) );
  release_cues( &list );
  return 0;
}

static int case_edge_touch( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "00:01.000 --> 00:05.000 line:0\r\n"
    "a\r\n\r\n"
    "00:01.000 --> 00:05.000 line:2\r\n"
    "b\r\n\r\n"
    "00:01.000 --> 00:05.000 line:4 position:25% align:start size:50%\r\n"
    "c\r\n\r\n"
    "00:01.000 --> 00:05.000 line:4 position:25% align:end size:50%\r\n"
    "d\r\n\r\n"
    "00:01.000 --> 00:05.000 line:100%\r\n"
    "e\r\n\r\n"
    "00:01.000 --> 00:05.000 line:0% position:0% align:start size:25%\r\n"
    "f\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[8];
  webvtt_uint count = 8;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 6 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 6 );
  TASK_CHECK( box_is( &boxes[0], 100, 0, 200, 20 ) );
  /* line:2 touches line:0's box (y 20 vs y 0..20): allowed. */
  TASK_CHECK( box_is( &boxes[1], 100, 20, 200, 20 ) );
  TASK_CHECK( box_is( &boxes[2], 100, 40, 100, 20 ) );
  /* Same row, touching c's left edge at x 100: allowed. */
  TASK_CHECK( box_is( &boxes[3], 0, 40, 100, 20 ) );
  /* line:100% sits flush against the bottom edge: still contained. */
  TASK_CHECK( box_is( &boxes[4], 100, 280, 200, 20 ) );
  /* line:0% sits flush against the top edge. */
  TASK_CHECK( box_is( &boxes[5], 0, 0, 50, 20 ) );
  release_cues( &list );
  return 0;
}

static int case_midpoint_search( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "00:01.000 --> 00:05.000 line:11\r\n"
    "blocker\r\n\r\n"
    "00:01.000 --> 00:05.000 line:55%\r\n"
    "mid\r\n\r\n"
    "00:01.000 --> 00:05.000 line:5\r\n"
    "low a\r\n\r\n"
    "00:01.000 --> 00:05.000 line:5\r\n"
    "low b\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[4];
  webvtt_uint count = 4;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 4 );
  /* Viewport block length 220, midpoint 110. */
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 220, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 4 );
  TASK_CHECK( box_is( &boxes[0], 100, 110, 200, 20 ) );
  /* line:55% -> preferred (220-20)*0.55 = 110, exactly the midpoint, so
     the search tries the positive block direction first: 120 and 100
     both collide with the blocker, 130 (touching it) wins over 90. */
  TASK_CHECK( box_is( &boxes[1], 100, 130, 200, 20 ) );
  TASK_CHECK( box_is( &boxes[2], 100, 50, 200, 20 ) );
  /* Preferred 50 is below the midpoint, so the search moves towards it:
     60 and 40 collide with "low a", 70 (touching) is accepted. */
  TASK_CHECK( box_is( &boxes[3], 100, 70, 200, 20 ) );
  release_cues( &list );
  return 0;
}

static int case_unplaceable( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "huge\r\n"
    "00:01.000 --> 00:05.000 line:0\r\n"
    "too tall\r\n\r\n"
    "00:01.000 --> 00:05.000 line:0\r\n"
    "normal\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[4];
  webvtt_uint count = 4;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 2 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, huge_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 2 );
  /* 400 tall box can never fit in a 300 high viewport: unplaced, and it
     must not block the next cue from taking line:0. */
  TASK_CHECK( !boxes[0].placed && boxes[0].cue == list.items[0] );
  TASK_CHECK( box_is( &boxes[1], 100, 0, 200, 20 ) );
  release_cues( &list );
  return 0;
}

static int case_defaults_and_intervals( void )
{
  static const char vtt[] =
    "WEBVTT\r\n\r\n"
    "00:02.000 --> 00:04.000\r\n"
    "plain\r\n\r\n";
  struct cue_list list;
  webvtt_cue_box boxes[2];
  webvtt_uint count;
  TASK_CHECK( parse_cues( vtt, &list ) );
  TASK_CHECK( list.count == 1 );
  /* Non-zero viewport origin; all settings at their parser defaults
     (auto line, position 50, size 100, align middle, horizontal). */
  count = 2;
  TASK_CHECK( layout( &list, 2000, 10, 20, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 1 );
  TASK_CHECK( box_is( &boxes[0], 110, 300, 200, 20 ) );
  /* Half-open interval [from, until): active at 2000 and 3999,
     inactive at 1999 and 4000. */
  count = 2;
  TASK_CHECK( layout( &list, 1999, 10, 20, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 0 );
  count = 2;
  TASK_CHECK( layout( &list, 3999, 10, 20, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 1 );
  count = 2;
  TASK_CHECK( layout( &list, 4000, 10, 20, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 0 );
  release_cues( &list );
  return 0;
}

static int case_seek_back_recompute( void )
{
  struct cue_list list;
  webvtt_cue_box first[8], boxes[8];
  webvtt_uint count = 8;
  TASK_CHECK( parse_cues( mixed_vtt, &list ) );
  TASK_CHECK( list.count == 5 );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      first, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 5 );
  /* At 4s the line:-1 cue has ended; the auto cue takes the bottom slot. */
  count = 8;
  TASK_CHECK( layout( &list, 4000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 4 );
  TASK_CHECK( box_is( &boxes[0], 100, 280, 200, 20 ) );
  TASK_CHECK( box_is( &boxes[1], 150, 0, 100, 20 ) );
  TASK_CHECK( box_is( &boxes[2], 190, 75, 20, 90 ) );
  TASK_CHECK( box_is( &boxes[3], 10, 75, 20, 150 ) );
  /* Seeking back reproduces exactly the earlier boxes. */
  count = 8;
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 5 );
  TASK_CHECK( boxes_equal( first, boxes, 5 ) );
  /* Layout did not touch the parsed cue settings. */
  TASK_CHECK( list.items[0]->settings.line == (int)WEBVTT_AUTO );
  TASK_CHECK( list.items[1]->settings.line == 0
              && list.items[1]->settings.size == 50 );
  TASK_CHECK( list.items[2]->settings.line == -1 );
  TASK_CHECK( list.items[3]->settings.vertical == WEBVTT_VERTICAL_LR
              && !list.items[3]->snap_to_lines );
  TASK_CHECK( list.items[4]->settings.vertical == WEBVTT_VERTICAL_RL
              && list.items[4]->settings.line == -2 );
  /* Everything has ended by 5s (half-open interval). */
  count = 8;
  TASK_CHECK( layout( &list, 5000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 0 );
  release_cues( &list );
  return 0;
}

static int case_count_query( void )
{
  struct cue_list list;
  webvtt_cue_box boxes[8];
  webvtt_uint count;
  TASK_CHECK( parse_cues( mixed_vtt, &list ) );
  TASK_CHECK( list.count == 5 );
  /* NULL box array reports the required capacity. */
  count = 0;
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      0, &count ) == WEBVTT_UNFINISHED );
  TASK_CHECK( count == 5 );
  /* Too-small box array does the same and writes nothing. */
  count = 2;
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_UNFINISHED );
  TASK_CHECK( count == 5 );
  /* Bad parameters are rejected. */
  count = 8;
  TASK_CHECK( webvtt_layout_cue_boxes( 0, 1, 2000, 0, 0, 400, 300,
                                       fixed_measure, 0, boxes,
                                       &count ) == WEBVTT_INVALID_PARAM );
  TASK_CHECK( webvtt_layout_cue_boxes( (const webvtt_cue *const *)list.items,
                                       list.count, 2000, 0, 0, 400, 300,
                                       0, 0, boxes,
                                       &count ) == WEBVTT_INVALID_PARAM );
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, 0 ) == WEBVTT_INVALID_PARAM );
  /* A well-formed call succeeds. */
  count = 8;
  TASK_CHECK( layout( &list, 2000, 0, 0, 400, 300, fixed_measure,
                      boxes, &count ) == WEBVTT_SUCCESS );
  TASK_CHECK( count == 5 );
  release_cues( &list );
  return 0;
}

const struct task_case task_cases[] = {
  { "layout", "mixed_writing_modes", case_mixed_writing_modes },
  { "layout", "auto_stacks_from_end", case_auto_stacks_from_end },
  { "layout", "size_position_align", case_size_position_align },
  { "boundaries", "edge_touch", case_edge_touch },
  { "boundaries", "midpoint_search", case_midpoint_search },
  { "boundaries", "unplaceable", case_unplaceable },
  { "compatibility", "defaults_and_intervals", case_defaults_and_intervals },
  { "compatibility", "seek_back_recompute", case_seek_back_recompute },
  { "compatibility", "count_query", case_count_query },
};
const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
