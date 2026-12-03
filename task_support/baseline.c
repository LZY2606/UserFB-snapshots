#include "fixture.h"
#include <stdlib.h>
int main(void) {
  struct tsm_screen *s;struct tsm_vte *v;struct picture p;char *text=NULL;int n;
  setup(&s,&v);feed(v,"A\xe4\xb8\xad" "BCD");image(s,&p);
  assert(p.ch[0][0]=='A');assert(p.ch[0][1]==0x4e2d && p.width[0][1]==2);
  assert(p.width[0][2]==0 && p.ch[0][3]=='B');
  tsm_screen_selection_start(s,3,0);tsm_screen_selection_target(s,4,0);
  n=tsm_screen_selection_copy(s,&text);assert(n==2 && memcmp(text,"BC",2)==0);free(text);
  image(s,&p);assert(p.inv[0][3] && p.inv[0][4] && !p.inv[0][0]);
  tsm_screen_selection_reset(s);feed(v,"\r\nxyz");image(s,&p);assert(p.ch[1][0]=='x');
  tsm_screen_move_to(s,1,1);tsm_screen_insert_chars(s,1);image(s,&p);
  assert(p.ch[1][0]=='x' && p.ch[1][2]=='y' && p.ch[1][3]=='z');
  tsm_screen_move_to(s,1,1);tsm_screen_delete_chars(s,1);image(s,&p);
  assert(p.ch[1][1]=='y' && p.ch[1][2]=='z');
  tsm_vte_unref(v);tsm_screen_unref(s);
  puts("BASELINE_OK utf8=U+4E2D width=2 continuation=0 copy=BC draw=selected ascii_ich_dch=xyz");return 0;
}
