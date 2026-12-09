// Print what lzfse_decode_buffer() returns for each input, with a 1 MiB buffer.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "lzfse.h"

int main(int argc, char **argv) {
  size_t cap = 1u << 20;
  uint8_t *out = malloc(cap);
  for (int i = 1; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) { perror(argv[i]); continue; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *in = malloc(n + 1);
    if (fread(in, 1, n, f) != (size_t)n) { fclose(f); free(in); continue; }
    fclose(f);
    size_t r = lzfse_decode_buffer(out, cap, in, (size_t)n, NULL);
    printf("%-40s in=%-7ld lzfse_decode_buffer=%zu\n", argv[i], n, r);
    free(in);
  }
  free(out);
  return 0;
}
