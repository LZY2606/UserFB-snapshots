#include "../jsmn.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Function realloc_it() is a wrapper function for standard realloc()
 * with one difference - it frees old memory pointer in case of realloc
 * failure. Thus, DO NOT use old data pointer in anyway after call to
 * realloc_it(). If your code has some kind of fallback algorithm if
 * memory can't be re-allocated - use standard realloc() instead.
 */
static inline void *realloc_it(void *ptrmem, size_t size) {
  void *p = realloc(ptrmem, size);
  if (!p) {
    free(ptrmem);
    fprintf(stderr, "realloc(): errno=%d\n", errno);
  }
  return p;
}

/*
 * An example of reading JSON from stdin and printing its content to stdout.
 * The output looks like YAML, but I'm not sure if it's really compatible.
 *
 * The parser is driven incrementally: a single jsmn_parser and a single
 * token table live for the whole feed.  Each read chunk is appended to the
 * accumulated buffer and jsmn_parse() is called again with the same parser
 * (JSMN_ERROR_PART just means "feed more bytes"; JSMN_ERROR_NOMEM means
 * "grow the token table and retry").  Every top-level value whose last byte
 * has arrived is dumped immediately, followed by a line with "...".
 */

static int dump(const char *js, jsmntok_t *t, size_t count, int indent) {
  int i, j, k;
  jsmntok_t *key;
  if (count == 0) {
    return 0;
  }
  if (t->type == JSMN_PRIMITIVE) {
    printf("%.*s", t->end - t->start, js + t->start);
    return 1;
  } else if (t->type == JSMN_STRING) {
    printf("'%.*s'", t->end - t->start, js + t->start);
    return 1;
  } else if (t->type == JSMN_OBJECT) {
    printf("\n");
    j = 0;
    for (i = 0; i < t->size; i++) {
      for (k = 0; k < indent; k++) {
        printf("  ");
      }
      key = t + 1 + j;
      j += dump(js, key, count - j, indent + 1);
      if (key->size > 0) {
        printf(": ");
        j += dump(js, t + 1 + j, count - j, indent + 1);
      }
      printf("\n");
    }
    return j + 1;
  } else if (t->type == JSMN_ARRAY) {
    j = 0;
    printf("\n");
    for (i = 0; i < t->size; i++) {
      for (k = 0; k < indent - 1; k++) {
        printf("  ");
      }
      printf("   - ");
      j += dump(js, t + 1 + j, count - j, indent + 1);
      printf("\n");
    }
    return j + 1;
  }
  return 0;
}

static void usage(const char *prog) {
  fprintf(stderr, "usage: %s [-b MAXREAD] [-s SEED]\n", prog);
  fprintf(stderr, "  -b MAXREAD  bytes handed to the parser per read (default BUFSIZ)\n");
  fprintf(stderr, "  -s SEED     vary each read between 1 and MAXREAD bytes\n");
}

/* Small deterministic generator so that a given -s reproduces the same
 * sequence of read sizes on every platform. */
static unsigned long next_rand(unsigned long *state) {
  *state = *state * 6364136223846793005UL + 1442695040888963407UL;
  return (*state >> 33);
}

/* A root token is ready to print once its value is fully contained in the
 * buffer.  Containers and strings get their end set only when the closing
 * bracket/quote is parsed.  A primitive is normally terminated by a
 * delimiter inside the buffer (its end is the delimiter offset, strictly
 * before jslen); but in the lenient non-strict build a primitive that runs
 * to the very end of the current buffer is tentatively committed with
 * end == jslen - it may still grow with the next chunk, so it is withheld
 * unless this is the final flush after EOF. */
static int root_is_complete(const size_t jslen, const jsmntok_t *t,
                            const int final_flush) {
  if (t->type == JSMN_OBJECT || t->type == JSMN_ARRAY ||
      t->type == JSMN_STRING) {
    return t->end != -1;
  }
  if (t->type == JSMN_PRIMITIVE) {
    if (t->end == -1) {
      return 0;
    }
    if ((size_t)t->end < jslen) {
      return 1;
    }
    return final_flush;
  }
  return 0;
}

/* Dump every not-yet-printed top-level value that is complete.  *printed is
 * a token-index cursor: dump() returns the number of tokens occupied by the
 * whole root subtree, so the next root starts at tok[*printed]. */
static void emit_ready(const char *js, const size_t jslen, jsmntok_t *tok,
                       const unsigned int toknext, unsigned int *printed,
                       const int final_flush) {
  int n;
  while (*printed < toknext) {
    jsmntok_t *root = &tok[*printed];
    if (!root_is_complete(jslen, root, final_flush)) {
      break;
    }
    n = dump(js, root, (size_t)toknext - *printed, 0);
    if (n <= 0) {
      break;
    }
    *printed += (unsigned int)n;
    printf("\n...\n");
  }
}

int main(int argc, char **argv) {
  int opt;
  char *js = NULL;
  size_t jslen = 0;
  size_t jscap = 0;
  size_t maxread = BUFSIZ;
  size_t newcap;
  unsigned int newcount;
  jsmntok_t *newtok;
  char *newjs;
  unsigned long rstate = 0;
  int randomize = 0;
  char *buf;
  unsigned int printed = 0;
  int got_data = 0;
  int last_r = JSMN_ERROR_PART;

  jsmn_parser p;
  jsmntok_t *tok;
  unsigned int tokcount = 256;

  while ((opt = getopt(argc, argv, "b:s:h")) != -1) {
    switch (opt) {
    case 'b':
      maxread = strtoul(optarg, NULL, 10);
      if (maxread == 0) {
        usage(argv[0]);
        return 1;
      }
      break;
    case 's':
      rstate = strtoul(optarg, NULL, 10);
      randomize = 1;
      break;
    default:
      usage(argv[0]);
      return 1;
    }
  }

  buf = malloc(maxread);
  if (buf == NULL) {
    fprintf(stderr, "malloc(): errno=%d\n", errno);
    return 3;
  }

  /* Prepare parser: one parser instance for the whole stream. */
  jsmn_init(&p);

  /* Allocate some tokens as a start; grown on JSMN_ERROR_NOMEM. */
  tok = malloc(sizeof(*tok) * tokcount);
  if (tok == NULL) {
    fprintf(stderr, "malloc(): errno=%d\n", errno);
    return 3;
  }

  for (;;) {
    size_t want = maxread;
    ssize_t nread;
    if (randomize) {
      want = 1 + next_rand(&rstate) % maxread;
    }
    /* Read another chunk; a pipe may hand over less than asked for */
    do {
      nread = read(STDIN_FILENO, buf, want);
    } while (nread < 0 && errno == EINTR);
    if (nread < 0) {
      fprintf(stderr, "read(): %zd, errno=%d\n", nread, errno);
      return 1;
    }
    if (nread == 0) {
      break;
    }
    got_data = 1;

    /* Append the chunk to the accumulated buffer, doubling capacity. */
    if (jslen + (size_t)nread + 1 > jscap) {
      newcap = jscap ? jscap : 4096;
      while (newcap < jslen + (size_t)nread + 1) {
        newcap *= 2;
      }
      newjs = realloc_it(js, newcap);
      if (newjs == NULL) {
        return 3;
      }
      js = newjs;
      jscap = newcap;
    }
    memcpy(js + jslen, buf, (size_t)nread);
    jslen += (size_t)nread;
    js[jslen] = '\0';

    /* Parse the growing buffer with the persistent parser.  NOMEM means the
     * token table is too small: grow it and call jsmn_parse again with the
     * same parser state, as documented. */
    for (;;) {
      last_r = jsmn_parse(&p, js, jslen, tok, tokcount);
      if (last_r != JSMN_ERROR_NOMEM) {
        break;
      }
      newcount = tokcount * 2;
      newtok = realloc_it(tok, sizeof(*tok) * newcount);
      if (newtok == NULL) {
        return 3;
      }
      tok = newtok;
      tokcount = newcount;
    }

    if (last_r == JSMN_ERROR_INVAL) {
      fprintf(stderr, "jsmn_parse(): error %d at offset %u\n", last_r,
              p.pos);
      return 4;
    }

    /* Print every top-level value completed by this chunk; a value still
     * open (or a primitive tentatively cut at the buffer end) waits. */
    emit_ready(js, jslen, tok, p.toknext, &printed, 0);
    fflush(stdout);
  }

  /* EOF reached.  No bytes at all is the same "unexpected EOF" condition
   * the whole-read prototype reported. */
  if (!got_data) {
    fprintf(stderr, "read(): unexpected EOF\n");
    return 2;
  }

  if (last_r == JSMN_ERROR_PART) {
    /* Truncated JSON: the completed top-level values were already emitted
     * as they finished; report the truncation with the historical code. */
    fflush(stdout);
    fprintf(stderr, "read(): unexpected EOF\n");
    return 2;
  }

  /* The final parse succeeded: flush a trailing primitive that only became
   * known-complete at EOF (e.g. a final number with no trailing newline). */
  emit_ready(js, jslen, tok, p.toknext, &printed, 1);
  fflush(stdout);

  return EXIT_SUCCESS;
}
