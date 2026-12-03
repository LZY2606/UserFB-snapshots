#include "fixture.h"
#include <stdlib.h>
int main(void) {
  struct tsm_screen *s;struct tsm_vte *v;struct picture p;char *text;int n;
  /* default coordinate selection keeps its columns, but an ICH landing on a
   * wide continuation cell collapses the wide glyph instead of splitting it */
  setup(&s,&v);feed(v,"A\xe4\xb8\xad" "BCD");
  tsm_screen_selection_start(s,3,0);tsm_screen_selection_target(s,4,0);
  feed(v,"\x1b[1;2H\x1b[@");image(s,&p);
  assert(p.ch[0][4]=='B' && p.ch[0][5]=='C');
  assert(p.ch[0][1]==0 && p.width[0][1]==1 && p.ch[0][2]==0);
  /* classic coordinate selection keeps its old copy format, NUL and all */
  n=tsm_screen_selection_copy(s,&text);assert(n==2 && (unsigned char)text[0]==0 && text[1]=='B');free(text);
  assert(p.inv[0][3] && p.inv[0][4] && !p.inv[0][5]);
  tsm_vte_unref(v);tsm_screen_unref(s);
  /* DCH on a continuation cell invalidates the whole wide glyph; the next
   * glyph moves into the freed column and no width-2 lead is left behind */
  setup(&s,&v);feed(v,"A\xe4\xb8\xad" "BCD");feed(v,"\x1b[1;3H\x1b[P");image(s,&p);
  assert(p.ch[0][1]==0 && p.width[0][1]==1);
  assert(p.ch[0][2]=='B' && p.width[0][2]==1);
  tsm_vte_unref(v);tsm_screen_unref(s);
  puts("GAP_OK wide_glyph_collapses_on_ich_dch copy=B no_split_width2");return 0;
}
