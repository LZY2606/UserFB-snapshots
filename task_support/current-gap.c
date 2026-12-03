#include "fixture.h"
#include <stdlib.h>
int main(void) {
  struct tsm_screen *s;struct tsm_vte *v;struct picture p;char *text;int n;
  setup(&s,&v);feed(v,"A\xe4\xb8\xad" "BCD");
  tsm_screen_selection_start(s,3,0);tsm_screen_selection_target(s,4,0);
  feed(v,"\x1b[1;2H\x1b[@");image(s,&p);
  assert(p.ch[0][4]=='B' && p.ch[0][5]=='C');
  n=tsm_screen_selection_copy(s,&text);assert(n==2 && (unsigned char)text[0]==0 && text[1]=='B');free(text);
  assert(p.inv[0][3] && p.inv[0][4] && !p.inv[0][5]);
  tsm_vte_unref(v);tsm_screen_unref(s);
  setup(&s,&v);feed(v,"A\xe4\xb8\xad" "BCD");feed(v,"\x1b[1;3H\x1b[P");image(s,&p);
  assert(p.ch[0][1]==0x4e2d && p.width[0][1]==2 && p.ch[0][2]=='B' && p.width[0][2]==1);
  tsm_vte_unref(v);tsm_screen_unref(s);
  puts("GAP_OK old_ich_copy=00,42 old_highlight=3,4 dch_lead_width=2 next_B_width=1");return 0;
}
