#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "libdeflate.h"
int main(void) {
  struct libdeflate_compressor *c = libdeflate_alloc_compressor(1);
  struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
  assert(c && d);
  char compressed[256], output[64];
  const char message[] = "synthetic inspection sample";
  size_t compressed_size = libdeflate_gzip_compress(c, message, sizeof message, compressed, sizeof compressed);
  assert(compressed_size > 0);
  size_t consumed = 0, produced = 0;
  assert(libdeflate_gzip_decompress_ex(d, compressed, compressed_size, output, sizeof output, &consumed, &produced) == LIBDEFLATE_SUCCESS);
  assert(consumed == compressed_size && produced == sizeof message && !memcmp(output,message,produced));
  libdeflate_free_compressor(c);
  libdeflate_free_decompressor(d);
  puts("libdeflate round-tripped trusted in-memory gzip");
}
