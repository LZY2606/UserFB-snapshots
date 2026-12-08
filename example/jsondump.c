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

int main(int argc, char **argv) {
  int r;
  int opt;
  int eof_expected = 0;
  char *js = NULL;
  size_t jslen = 0;
  size_t maxread = BUFSIZ;
  unsigned long rstate = 0;
  int randomize = 0;
  char *buf;
  unsigned int printed = 0;

  jsmn_parser p;
  jsmntok_t *tok;
  size_t tokcount = 2;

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

  /* Prepare parser */
  jsmn_init(&p);

  /* Allocate some tokens as a start */
  tok = malloc(sizeof(*tok) * tokcount);
  if (tok == NULL) {
    fprintf(stderr, "malloc(): errno=%d\n", errno);
    return 3;
  }

  for (;;) {
    size_t want = maxread;
    if (randomize) {
      want = 1 + next_rand(&rstate) % maxread;
    }
    /* Read another chunk; a pipe may hand over less than asked for */
    do {
      r = read(STDIN_FILENO, buf, want);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
      fprintf(stderr, "read(): %d, errno=%d\n", r, errno);
      return 1;
    }
    if (r == 0) {
      if (eof_expected != 0) {
        return 0;
      } else {
        fprintf(stderr, "read(): unexpected EOF\n");
        return 2;
      }
    }

    js = realloc_it(js, jslen + r + 1);
    if (js == NULL) {
      return 3;
    }
    memcpy(js + jslen, buf, r);
    jslen = jslen + r;
    js[jslen] = '\0';

    jsmn_init(&p);
  again:
    r = jsmn_parse(&p, js, jslen, tok, tokcount);
    if (r < 0) {
      if (r == JSMN_ERROR_NOMEM) {
        tokcount = tokcount * 2;
        tok = realloc_it(tok, sizeof(*tok) * tokcount);
        if (tok == NULL) {
          return 3;
        }
        goto again;
      }
      if (r != JSMN_ERROR_PART) {
        fprintf(stderr, "jsmn_parse(): error %d at offset %u\n", r, p.pos);
        return 4;
      }
      eof_expected = 0;
    } else {
      eof_expected = 1;
    }

    /* Print every top-level value that has been completed since the
     * previous call, even if a later value is still open. */
    while (printed < p.toknext && tok[printed].end != -1) {
      int n = dump(js, tok + printed, p.toknext - printed, 0);
      if (n <= 0) {
        break;
      }
      printed += n;
      printf("\n...\n");
    }
    fflush(stdout);
  }

  return EXIT_SUCCESS;
}
