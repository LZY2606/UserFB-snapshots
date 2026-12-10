#include <stdio.h>
#include "blosc2.h"
#include "frame.h"

int main(int argc, char **argv) {
  if (argc < 2) return 2;
  blosc2_init();
  blosc2_schunk *s = blosc2_schunk_open(argv[1]);
  if (!s) { printf("OPEN-FAIL\n"); return 1; }
  printf("OPEN-OK nchunks=%lld nbytes=%lld chunksize=%d\n",
         (long long) s->nchunks, (long long) s->nbytes, s->chunksize);
  int64_t *off = blosc2_frame_get_offsets(s);
  if (off) {
    for (int64_t i = 0; i < s->nchunks && i < 8; i++)
      printf("off[%lld]=%lld (0x%llx)\n", (long long) i, (long long) off[i],
             (unsigned long long) (uint64_t) off[i]);
    free(off);
  } else {
    printf("GET-OFFSETS-FAIL\n");
  }
  int32_t buf[64];
  int rc = blosc2_schunk_decompress_chunk(s, 0, buf, sizeof(buf));
  printf("decompress chunk0 rc=%d first=%d\n", rc, rc > 0 ? buf[0] : 0);
  blosc2_schunk_free(s);
  blosc2_destroy();
  return 0;
}
