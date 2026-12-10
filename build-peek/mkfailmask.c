/* Recreate test_failed_read_mask.b2nd setup and leave the file for inspection. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "blosc2.h"
#include "b2nd.h"

#define NROWS 64
#define NCOLS 64
static int32_t data[NROWS * NCOLS];

int main(void) {
  for (int i = 0; i < NROWS * NCOLS; i++) data[i] = (int32_t)(i * 7 + (i % 13));
  blosc2_init();
  blosc2_cparams cparams = BLOSC2_CPARAMS_DEFAULTS;
  cparams.typesize = sizeof(int32_t);
  cparams.nthreads = 1;
  cparams.filters[BLOSC2_MAX_FILTERS - 2] = BLOSC_DELTA;
  blosc2_storage storage = {.contiguous = true, .urlpath = "fm.b2nd", .cparams = &cparams};
  int64_t shape[] = {NROWS, NCOLS};
  int32_t chunkshape[] = {NROWS / 2, NCOLS};
  int32_t blockshape[] = {NROWS / 8, NCOLS};
  b2nd_context_t *ctx = b2nd_create_ctx(&storage, 2, shape, chunkshape, blockshape, NULL, 0, NULL, 0);
  if (!ctx) { printf("ctx fail\n"); return 1; }
  b2nd_array_t *array = NULL;
  int rc = b2nd_from_cbuffer(ctx, &array, data, sizeof(data));
  printf("b2nd_from_cbuffer rc=%d\n", rc);
  b2nd_free_ctx(ctx);
  b2nd_free(array);
  blosc2_destroy();
  return rc == 0 ? 0 : 1;
}
