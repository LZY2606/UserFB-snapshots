#include "xmp.h"
#include <stdio.h>
int main(void) {
  xmp_context c=xmp_create_context();
  if(!c || xmp_load_module(c,"test-dev/data/test.xm") || xmp_start_player(c,44100,0)) return 1;
  if(xmp_play_frame(c)) return 2;
  struct xmp_frame_info f;
  xmp_get_frame_info(c,&f);
  if(f.buffer_size <= 0 || f.frame_time <= 0 || f.bpm <= 0) return 3;
  xmp_end_player(c); xmp_release_module(c); xmp_free_context(c); puts("XMP_PLAY_TIMED_FRAME_OK"); return 0;
}
