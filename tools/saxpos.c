/* saxpos -- feed an XML document to Expat in arbitrary chunks and report
   where each SAX event happened.

   Usage:
     saxpos [options] [FILE]

   Options:
     --chunks SPEC   how to slice the input before handing it to the parser:
                       whole        one XML_Parse call (default)
                       N            fixed slices of N bytes
                       rand:SEED:M  pseudo-random slices of 1..M bytes
     --api parse|buffer
                     feed through XML_Parse (default) or through
                     XML_GetBuffer + XML_ParseBuffer
     --quiet         do not print per-element lines; only count elements and
                     print the final status line (positions are only asked
                     for when the parser reports an error)
     --synth MIB     ignore FILE and parse a generated log document of about
                     MIB mebibytes; the generator closes it with a mismatched
                     end tag so the run always ends in an error, and prints
                     where it wrote that tag
     --stats         print peak resident set size at the end

   Output lines (non-quiet mode):
     S <name> <line>:<col>@<byte>     start tag
     E <name> <line>:<col>@<byte>     end tag
     P <target> <line>:<col>@<byte>   processing instruction
     C <line>:<col>@<byte>            comment
   Final line:
     OK elements=<n>
     ERR <code> <message> <line>:<col>@<byte> elements=<n>
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <sys/resource.h>

#include "expat.h"

static int g_quiet = 0;
static unsigned long long g_elements = 0;

static void
print_pos(XML_Parser p) {
  printf(" %" PRIu64 ":%" PRIu64 "@%" PRId64 "\n",
         XML_GetCurrentLineNumber64(p), XML_GetCurrentColumnNumber64(p),
         XML_GetCurrentByteIndex64(p));
}

static void XMLCALL
on_start(void *ud, const XML_Char *name, const XML_Char **atts) {
  XML_Parser p = (XML_Parser)ud;
  (void)atts;
  g_elements++;
  if (g_quiet)
    return;
  printf("S %s", name);
  print_pos(p);
}

static void XMLCALL
on_end(void *ud, const XML_Char *name) {
  XML_Parser p = (XML_Parser)ud;
  if (g_quiet)
    return;
  printf("E %s", name);
  print_pos(p);
}

static void XMLCALL
on_pi(void *ud, const XML_Char *target, const XML_Char *data) {
  XML_Parser p = (XML_Parser)ud;
  (void)data;
  if (g_quiet)
    return;
  printf("P %s", target);
  print_pos(p);
}

static void XMLCALL
on_comment(void *ud, const XML_Char *data) {
  XML_Parser p = (XML_Parser)ud;
  (void)data;
  if (g_quiet)
    return;
  printf("C");
  print_pos(p);
}

/* ---- input sources ---------------------------------------------------- */

typedef struct {
  /* file mode */
  char *data;
  size_t len;
  size_t off;
  /* synth mode */
  int synth;
  uint64_t target;
  uint64_t produced;
  uint64_t line;   /* 1-based line of the next byte to be generated */
  uint64_t col;    /* 0-based column (in characters) of the next byte */
  unsigned long rec;
  int finished;
  char pending[512];
  size_t pend_len, pend_off;
  uint64_t err_line, err_col, err_byte;
} Source;

static void
synth_account(Source *s, const char *t, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    unsigned char c = (unsigned char)t[i];
    if (c == '\n') {
      if (i > 0 && t[i - 1] == '\r')
        continue;
      s->line++;
      s->col = 0;
    } else if (c == '\r') {
      s->line++;
      s->col = 0;
    } else if ((c & 0xC0) != 0x80) {
      s->col++;
    }
  }
}

static void
synth_refill(Source *s) {
  static const char *words[] = {"alpha", "br\xC3\xBC" "cke", "\xE6\x97\xA5\xE5\xBF\x97",
                                "gamma", "na\xC3\xAFve", "delta"};
  int n;
  if (s->produced == 0) {
    n = snprintf(s->pending, sizeof(s->pending),
                 "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<log>\n");
  } else if (s->produced < s->target) {
    unsigned long r = s->rec++;
    const char *w = words[r % 6];
    const char *eol = (r % 7 == 3) ? "\r\n" : "\n";
    n = snprintf(s->pending, sizeof(s->pending),
                 "  <rec id=\"%lu\" kind=\"%s\">%s %lu%s    <!-- r%lu -->"
                 "<v>%lu</v></rec>%s",
                 r, w, w, r * 2654435761UL % 100000UL, eol, r, r % 977, eol);
  } else if (! s->finished) {
    /* the mismatched end tag: "</logx>" closes "<log>" */
    n = snprintf(s->pending, sizeof(s->pending), "</logx>\n");
    /* Expat points at the tag name, two characters past "</" */
    s->err_line = s->line;
    s->err_col = s->col + 2;
    s->err_byte = s->produced + 2;
    s->finished = 1;
  } else {
    n = 0;
  }
  s->pend_len = (size_t)n;
  s->pend_off = 0;
  synth_account(s, s->pending, s->pend_len);
}

/* Copies up to `want` bytes into `dst`; returns count, 0 at end. */
static size_t
source_read(Source *s, char *dst, size_t want) {
  if (! s->synth) {
    size_t n = s->len - s->off;
    if (n > want)
      n = want;
    memcpy(dst, s->data + s->off, n);
    s->off += n;
    return n;
  }
  size_t got = 0;
  while (got < want) {
    if (s->pend_off == s->pend_len) {
      synth_refill(s);
      if (s->pend_len == 0)
        break;
    }
    size_t n = s->pend_len - s->pend_off;
    if (n > want - got)
      n = want - got;
    memcpy(dst + got, s->pending + s->pend_off, n);
    s->pend_off += n;
    s->produced += n;
    got += n;
  }
  return got;
}

static int
source_done(Source *s) {
  if (! s->synth)
    return s->off >= s->len;
  return s->finished && s->pend_off == s->pend_len;
}

/* ---- chunk sizes ------------------------------------------------------ */

typedef struct {
  int mode; /* 0 whole, 1 fixed, 2 random */
  size_t fixed;
  uint64_t state;
  size_t max;
} Chunker;

static size_t
next_chunk(Chunker *c) {
  if (c->mode == 1)
    return c->fixed;
  if (c->mode == 2) {
    c->state = c->state * 6364136223846793005ULL + 1442695040888963407ULL;
    return 1 + (size_t)((c->state >> 33) % c->max);
  }
  return (size_t)1 << 30;
}

static char *
slurp(const char *path, size_t *len) {
  FILE *f = path ? fopen(path, "rb") : stdin;
  if (! f) {
    perror(path);
    exit(2);
  }
  size_t cap = 1 << 16, n = 0;
  char *buf = malloc(cap);
  for (;;) {
    if (n == cap) {
      cap *= 2;
      buf = realloc(buf, cap);
    }
    size_t r = fread(buf + n, 1, cap - n, f);
    if (r == 0)
      break;
    n += r;
  }
  if (path)
    fclose(f);
  *len = n;
  return buf;
}

static long long
peak_rss_bytes(void) {
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
  return (long long)ru.ru_maxrss;
#else
  return (long long)ru.ru_maxrss * 1024LL;
#endif
}

int
main(int argc, char **argv) {
  const char *path = NULL;
  const char *spec = "whole";
  int use_buffer_api = 0, stats = 0;
  double synth_mib = 0;
  int i;

  for (i = 1; i < argc; i++) {
    if (! strcmp(argv[i], "--chunks") && i + 1 < argc)
      spec = argv[++i];
    else if (! strcmp(argv[i], "--api") && i + 1 < argc)
      use_buffer_api = ! strcmp(argv[++i], "buffer");
    else if (! strcmp(argv[i], "--quiet"))
      g_quiet = 1;
    else if (! strcmp(argv[i], "--stats"))
      stats = 1;
    else if (! strcmp(argv[i], "--synth") && i + 1 < argc)
      synth_mib = atof(argv[++i]);
    else if (argv[i][0] == '-' && argv[i][1]) {
      fprintf(stderr, "unknown option %s\n", argv[i]);
      return 2;
    } else
      path = argv[i];
  }

  Chunker ch = {0, 0, 0, 0};
  if (! strncmp(spec, "rand:", 5)) {
    unsigned long long seed = 0, max = 0;
    if (sscanf(spec + 5, "%llu:%llu", &seed, &max) != 2 || max == 0) {
      fprintf(stderr, "bad --chunks %s\n", spec);
      return 2;
    }
    ch.mode = 2;
    ch.state = seed * 2 + 1;
    ch.max = (size_t)max;
  } else if (strcmp(spec, "whole")) {
    ch.mode = 1;
    ch.fixed = (size_t)strtoull(spec, NULL, 10);
    if (ch.fixed == 0) {
      fprintf(stderr, "bad --chunks %s\n", spec);
      return 2;
    }
  }

  Source src;
  memset(&src, 0, sizeof(src));
  if (synth_mib > 0) {
    src.synth = 1;
    src.target = (uint64_t)(synth_mib * 1024 * 1024);
    src.line = 1;
    if (ch.mode == 0) {
      fprintf(stderr, "--synth needs --chunks N or rand:SEED:M\n");
      return 2;
    }
  } else {
    src.data = slurp(path, &src.len);
  }

  XML_Parser p = XML_ParserCreate(NULL);
  XML_SetUserData(p, p);
  XML_SetElementHandler(p, on_start, on_end);
  XML_SetProcessingInstructionHandler(p, on_pi);
  XML_SetCommentHandler(p, on_comment);

  size_t scratch_cap = 1 << 16;
  char *scratch = malloc(scratch_cap);
  int ok = 1;
  for (;;) {
    size_t want = next_chunk(&ch);
    if (! src.synth && want > src.len - src.off)
      want = src.len - src.off;
    size_t got;
    if (use_buffer_api) {
      void *buf = XML_GetBuffer64(p, want ? want : 1);
      if (! buf) {
        ok = 0;
        break;
      }
      got = source_read(&src, buf, want);
    } else {
      if (want > scratch_cap) {
        scratch_cap = want;
        scratch = realloc(scratch, scratch_cap);
      }
      got = source_read(&src, scratch, want);
    }
    int last = source_done(&src);
    enum XML_Status st = use_buffer_api
                             ? XML_ParseBuffer64(p, got, last)
                             : XML_Parse(p, scratch, (int)got, last);
    if (st != XML_STATUS_OK) {
      ok = 0;
      break;
    }
    if (last)
      break;
  }

  if (ok) {
    printf("OK elements=%llu\n", g_elements);
  } else {
    printf("ERR %d %s %" PRIu64 ":%" PRIu64 "@%" PRId64 " elements=%llu\n",
           (int)XML_GetErrorCode(p), XML_ErrorString(XML_GetErrorCode(p)),
           XML_GetCurrentLineNumber64(p), XML_GetCurrentColumnNumber64(p),
           XML_GetCurrentByteIndex64(p), g_elements);
  }
  if (src.synth)
    printf("GEN bad end tag name written at %" PRIu64 ":%" PRIu64 "@%" PRIu64
           "\n",
           src.err_line, src.err_col, src.err_byte);
  if (stats)
    printf("RSS peak=%.1f MiB\n", peak_rss_bytes() / 1048576.0);
  XML_ParserFree(p);
  free(scratch);
  free(src.data);
  return 0;
}
