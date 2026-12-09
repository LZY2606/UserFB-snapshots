/* Streams a .br file through BrotliDecoderDecompressStream the way our ingest
   service does: fixed-size input reads and a small output window.

   usage: replay <file.br> [input_chunk] [output_chunk]

   Prints the decoder result, decoded size, and how many times the decoder
   called the allocator passed to BrotliDecoderCreateInstance. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <brotli/decode.h>

static long alloc_calls = 0;
static size_t live = 0, peak = 0;

typedef struct { size_t size; size_t pad; } Header;

static void* counting_alloc(void* opaque, size_t size) {
  Header* h = (Header*)malloc(sizeof(Header) + size);
  (void)opaque;
  if (!h) return NULL;
  h->size = size;
  alloc_calls++;
  live += size;
  if (live > peak) peak = live;
  return h + 1;
}

static void counting_free(void* opaque, void* p) {
  Header* h;
  (void)opaque;
  if (!p) return;
  h = (Header*)p - 1;
  live -= h->size;
  free(h);
}

int main(int argc, char** argv) {
  FILE* f;
  long n;
  uint8_t* in;
  uint8_t* out;
  size_t in_chunk, out_chunk, pos = 0, avail_in = 0, total = 0;
  const uint8_t* next_in;
  BrotliDecoderState* s;
  BrotliDecoderResult r = BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT;
  const char* status;

  if (argc < 2) {
    fprintf(stderr, "usage: %s <file.br> [input_chunk] [output_chunk]\n", argv[0]);
    return 2;
  }
  f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  fseek(f, 0, SEEK_SET);
  in = (uint8_t*)malloc((size_t)n + 1);
  if (fread(in, 1, (size_t)n, f) != (size_t)n) { perror("read"); return 2; }
  fclose(f);
  in_chunk = argc > 2 ? (size_t)atol(argv[2]) : 4096;
  out_chunk = argc > 3 ? (size_t)atol(argv[3]) : 4096;
  if (in_chunk == 0) in_chunk = 1;
  if (out_chunk == 0) out_chunk = 1;
  out = (uint8_t*)malloc(out_chunk);

  s = BrotliDecoderCreateInstance(counting_alloc, counting_free, NULL);
  next_in = in;
  for (;;) {
    size_t avail_out = out_chunk;
    uint8_t* next_out = out;
    if (r == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT) {
      size_t k = (size_t)n - pos < in_chunk ? (size_t)n - pos : in_chunk;
      if (k == 0) break;
      next_in = in + pos;
      avail_in = k;
      pos += k;
    }
    r = BrotliDecoderDecompressStream(s, &avail_in, &next_in, &avail_out,
                                      &next_out, NULL);
    total += (size_t)(next_out - out);
    if (r == BROTLI_DECODER_RESULT_NEEDS_MORE_INPUT) {
      pos -= avail_in;
      avail_in = 0;
      continue;
    }
    if (r == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT) continue;
    break;
  }
  if (r == BROTLI_DECODER_RESULT_SUCCESS) {
    status = (avail_in || pos < (size_t)n) ? "trailing-data" : "ok";
  } else if (r == BROTLI_DECODER_RESULT_ERROR) {
    status = BrotliDecoderErrorString(BrotliDecoderGetErrorCode(s));
  } else {
    status = "truncated";
  }
  printf("%s in=%zu out=%zu: %s, %zu bytes, allocator calls=%ld, peak heap=%zu\n",
         argv[1], in_chunk, out_chunk, status, total, alloc_calls, peak);
  BrotliDecoderDestroyInstance(s);
  free(out);
  free(in);
  return r == BROTLI_DECODER_RESULT_ERROR ? 1 : 0;
}
