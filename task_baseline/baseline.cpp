#define SPRITEBATCH_IMPLEMENTATION
#include "cute_spritebatch.h"
#include <cassert>
#include <cstdio>
#include <cstring>
struct State { int calls=0, sprites=0; SPRITEBATCH_U64 textures=0; };
static void batch(spritebatch_sprite_t *sprites,int count,int width,int height,void *data) {
 State &s=*static_cast<State *>(data); assert(width>0 && height>0 && count>0);
 for (int i=0;i<count;++i) assert(sprites[i].texture_id!=0);
 ++s.calls; s.sprites+=count;
}
static void pixels(SPRITEBATCH_U64 id,void *to,int bytes,void *) { std::memset(to,(int)id,bytes); }
static SPRITEBATCH_U64 texture(void *,int,int,void *data) { return ++static_cast<State *>(data)->textures; }
static void destroy(SPRITEBATCH_U64,void *) {}
int main() {
 State s; spritebatch_config_t c; spritebatch_set_default_config(&c);
 c.batch_callback=batch; c.get_pixels_callback=pixels; c.generate_texture_callback=texture; c.delete_texture_callback=destroy;
 spritebatch_t b; assert(spritebatch_init(&b,&c,&s)==0);
 spritebatch_sprite_t one={}; one.image_id=17; one.w=2; one.h=2; one.geom.sx=one.geom.sy=1;one.geom.c=1;
 spritebatch_push(&b,one); one.geom.x=5; spritebatch_push(&b,one);
 spritebatch_flush(&b); assert(s.calls==1 && s.sprites==2 && s.textures==1);
 spritebatch_term(&b);
 std::puts("BASELINE_OK same_texture_batch_calls=1 sprites=2");
}
