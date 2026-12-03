#ifndef LOCAL_TERMINAL_FIXTURE_H
#define LOCAL_TERMINAL_FIXTURE_H
#include "libtsm.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
struct picture { uint32_t ch[8][24]; unsigned width[8][24]; unsigned inv[8][24]; };
static int record(struct tsm_screen *s, uint64_t id, const uint32_t *ch, size_t len,
                  unsigned width, unsigned x, unsigned y, const struct tsm_screen_attr *a,
                  tsm_age_t age, void *data) {
  struct picture *p=data; (void)s;(void)id;(void)len;(void)age;
  if(x<24 && y<8) {p->ch[y][x]=ch?*ch:0;p->width[y][x]=width;p->inv[y][x]=a->inverse;}
  return 0;
}
static void output(struct tsm_vte *v,const char *data,size_t len,void *opaque) {
  (void)v;(void)data;(void)len;(void)opaque;
}
static void setup(struct tsm_screen **s,struct tsm_vte **v) {
  assert(tsm_screen_new(s,NULL,NULL)==0);assert(tsm_screen_resize(*s,8,3)==0);
  assert(tsm_vte_new(v,*s,output,NULL,NULL,NULL)==0);
  tsm_screen_set_flags(*s,TSM_SCREEN_HIDE_CURSOR);
}
static void image(struct tsm_screen *s,struct picture *p) {memset(p,0,sizeof(*p));tsm_screen_draw(s,record,p);}
static void feed(struct tsm_vte *v,const char *s) {tsm_vte_input(v,s,strlen(s));}
#endif
