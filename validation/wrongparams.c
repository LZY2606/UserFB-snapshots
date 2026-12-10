#include <aubio.h>
#include <assert.h>
#include <stdio.h>
int main(void) {
  unsigned win = 1024, hop = 256, sr = 44100;
  assert(new_aubio_tempo("undefined", win, hop, sr) == NULL);
  assert(new_aubio_tempo("default", hop, win, sr) == NULL);
  assert(new_aubio_tempo("default", win, 0, sr) == NULL);
  assert(new_aubio_tempo("default", 1, 1, sr) == NULL);
  assert(new_aubio_tempo("default", win, hop, 0) == NULL);
  aubio_tempo_t *t = new_aubio_tempo("default", 2048, 2048, 500);
  assert(t != NULL);
  del_aubio_tempo(t);
  /* setters/getters; AUBIO_OK == 0, AUBIO_FAIL == 1 */
  t = new_aubio_tempo("default", win, hop, sr);
  assert(t);
  assert(aubio_tempo_set_silence(t, -80.) == 0);
  assert(aubio_tempo_set_threshold(t, 0.5) == 0);
  assert(aubio_tempo_get_threshold(t) == 0.5f);
  assert(aubio_tempo_set_delay_ms(t, 10.) == 0);
  assert(aubio_tempo_get_delay_ms(t) == 10.f);
  assert(aubio_tempo_set_tatum_signature(t, 8) == 0);
  assert(aubio_tempo_set_tatum_signature(t, 0) == 1);
  assert(aubio_tempo_set_tatum_signature(t, 65) == 1);
  del_aubio_tempo(t);
  aubio_cleanup();
  printf("WRONG-PARAM AND SETTER TESTS PASSED\n");
  return 0;
}
