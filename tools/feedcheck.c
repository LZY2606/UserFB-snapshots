/* feedcheck: parse a document in one piece and again through
 * cmark_parser_feed() in fixed-size pieces, then compare the
 * --sourcepos XML and the number of allocator calls. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cmark.h"

static long n_alloc;
static void *cnt_calloc(size_t n, size_t s) { void *p = calloc(n, s); if (!p) abort(); n_alloc++; return p; }
static void *cnt_realloc(void *p, size_t s) { void *q = realloc(p, s); if (!q) abort(); n_alloc++; return q; }
static cmark_mem cnt_mem = {cnt_calloc, cnt_realloc, free};

static char *parse(const char *buf, size_t len, size_t chunk, long *allocs) {
  n_alloc = 0;
  cmark_parser *p = cmark_parser_new_with_mem(CMARK_OPT_SOURCEPOS, &cnt_mem);
  if (chunk == 0) chunk = len ? len : 1;
  for (size_t i = 0; i < len; i += chunk)
    cmark_parser_feed(p, buf + i, len - i < chunk ? len - i : chunk);
  cmark_node *doc = cmark_parser_finish(p);
  *allocs = n_alloc;
  cmark_parser_free(p);
  char *xml = cmark_render_xml(doc, CMARK_OPT_SOURCEPOS);
  cmark_node_free(doc);
  return xml;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s FILE [CHUNK]\n", argv[0]); return 2; }
  size_t chunk = argc > 2 ? (size_t)atol(argv[2]) : 1;
  FILE *f = fopen(argv[1], "rb");
  if (!f) { perror(argv[1]); return 2; }
  fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
  char *buf = malloc(len + 1);
  if (fread(buf, 1, len, f) != (size_t)len) { perror("read"); return 2; }
  fclose(f);
  long a_whole, a_chunk;
  char *x_whole = parse(buf, len, 0, &a_whole);
  char *x_chunk = parse(buf, len, chunk, &a_chunk);
  printf("bytes            %ld\n", len);
  printf("allocs whole     %ld (%.2f per KiB)\n", a_whole, a_whole * 1024.0 / len);
  printf("allocs chunk=%-5zu%ld (%.2f per KiB)\n", chunk, a_chunk, a_chunk * 1024.0 / len);
  if (strcmp(x_whole, x_chunk) == 0) {
    printf("xml              identical\n");
    return 0;
  }
  const char *a = x_whole, *b = x_chunk; int line = 1;
  while (*a && *a == *b) { if (*a == '\n') line++; a++; b++; }
  const char *la = a, *lb = b;
  while (la > x_whole && la[-1] != '\n') la--;
  while (lb > x_chunk && lb[-1] != '\n') lb--;
  printf("xml              DIFFERENT at xml line %d\n", line);
  printf("  whole: %.*s\n", (int)strcspn(la, "\n"), la);
  printf("  chunk: %.*s\n", (int)strcspn(lb, "\n"), lb);
  return 1;
}
