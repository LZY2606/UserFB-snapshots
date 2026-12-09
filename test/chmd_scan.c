/* chmd_scan: open a CHM file the way our ingest service does, then
 *  - look up every listed name (plus FILE.names, if present) with
 *    fast_find(), both on a fast_open() header and on the full header,
 *    and report results that disagree with the full directory listing
 *  - extract every file in listing order, then again in content-offset
 *    order, and report how many bytes were read from the CHM each time
 *    and whether both passes produced the same file contents
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/types.h>
#include <mspack.h>

struct sfile { int out; FILE *fp; unsigned long long h, n; };

static unsigned long long rd_bytes, rd_calls;
static unsigned long long last_h, last_n;

static struct mspack_file *s_open(struct mspack_system *self, const char *name, int mode) {
  struct sfile *f = calloc(1, sizeof(*f)); (void) self;
  if (!f) return NULL;
  if (mode == MSPACK_SYS_OPEN_READ) {
    if (!(f->fp = fopen(name, "rb"))) { free(f); return NULL; }
  } else { f->out = 1; f->h = 0xcbf29ce484222325ULL; }
  return (struct mspack_file *) f;
}
static void s_close(struct mspack_file *file) {
  struct sfile *f = (struct sfile *) file;
  if (!f) return;
  if (f->out) { last_h = f->h; last_n = f->n; } else fclose(f->fp);
  free(f);
}
static int s_read(struct mspack_file *file, void *buf, int bytes) {
  struct sfile *f = (struct sfile *) file; size_t r;
  if (!f || f->out || bytes < 0) return -1;
  r = fread(buf, 1, (size_t) bytes, f->fp);
  rd_calls++; rd_bytes += r;
  return (r == 0 && ferror(f->fp)) ? -1 : (int) r;
}
static int s_write(struct mspack_file *file, void *buf, int bytes) {
  struct sfile *f = (struct sfile *) file; const unsigned char *p = buf; int i;
  if (!f || !f->out || bytes < 0) return -1;
  for (i = 0; i < bytes; i++) { f->h ^= p[i]; f->h *= 0x100000001b3ULL; }
  f->n += (unsigned long long) bytes;
  return bytes;
}
static int s_seek(struct mspack_file *file, off_t off, int mode) {
  struct sfile *f = (struct sfile *) file;
  if (!f || f->out) return -1;
  return fseeko(f->fp, off, mode == MSPACK_SYS_SEEK_START ? SEEK_SET :
                mode == MSPACK_SYS_SEEK_CUR ? SEEK_CUR : SEEK_END) ? -1 : 0;
}
static off_t s_tell(struct mspack_file *file) {
  struct sfile *f = (struct sfile *) file;
  return (!f || f->out) ? -1 : ftello(f->fp);
}
static void s_msg(struct mspack_file *file, const char *fmt, ...) { (void) file; (void) fmt; }
static void *s_alloc(struct mspack_system *self, size_t n) { (void) self; return malloc(n); }
static void s_free(void *p) { free(p); }
static void s_copy(void *s, void *d, size_t n) { memmove(d, s, n); }
static struct mspack_system scan_sys = {
  s_open, s_close, s_read, s_write, s_seek, s_tell, s_msg, s_alloc, s_free, s_copy, NULL
};

static int same_name(const char *a, const char *b) {
  for (; *a && *b; a++, b++) {
    int x = (unsigned char) *a, y = (unsigned char) *b;
    if (x >= 'A' && x <= 'Z') x += 32;
    if (y >= 'A' && y <= 'Z') y += 32;
    if (x != y) return 0;
  }
  return *a == *b;
}

static int lookup(struct mschm_decompressor *d, struct mschmd_header *full,
                  struct mschmd_header *h, const char *name, const char *how)
{
  struct mschmd_file r, *f;
  if (d->fast_find(d, h, name, &r, (int) sizeof(r)) || !r.section) return 0;
  for (f = full->files; f; f = f->next)
    if (same_name(f->filename, name) && f->section->id == r.section->id &&
        f->offset == r.offset && f->length == r.length) return 0;
  for (f = full->sysfiles; f; f = f->next)
    if (same_name(f->filename, name) && f->section->id == r.section->id &&
        f->offset == r.offset && f->length == r.length) return 0;
  printf("  MISMATCH %s: %s -> section %d offset %lld length %lld, not in listing\n",
         how, name, r.section->id, (long long) r.offset, (long long) r.length);
  return 1;
}

static int by_offset(const void *a, const void *b) {
  const struct mschmd_file *x = *(struct mschmd_file * const *) a;
  const struct mschmd_file *y = *(struct mschmd_file * const *) b;
  if (x->section->id != y->section->id) return x->section->id - y->section->id;
  return (x->offset > y->offset) - (x->offset < y->offset);
}

int main(int argc, char *argv[]) {
  int a;
  setvbuf(stdout, NULL, _IOLBF, 0);
  for (a = 1; a < argc; a++) {
    struct mschm_decompressor *d = mspack_create_chm_decompressor(&scan_sys);
    struct mschmd_header *chm, *fast;
    struct mschmd_file *f, **list;
    unsigned long long *h1, *n1, bytes_listing, bytes_offset;
    char **nm;
    int n = 0, i, bad = 0, err1 = 0, err2 = 0;
    char names[4096];
    FILE *nf;

    printf("%s\n", argv[a]);
    if (!d) return 1;
    rd_bytes = rd_calls = 0;
    if (!(chm = d->open(d, argv[a]))) {
      printf("  open failed, error %d\n", d->last_error(d));
      if ((fast = d->fast_open(d, argv[a]))) {
        snprintf(names, sizeof(names), "%s.names", argv[a]);
        if ((nf = fopen(names, "r"))) {
          struct mschmd_file r;
          while (fgets(names, sizeof(names), nf)) {
            names[strcspn(names, "\r\n")] = 0;
            if (names[0]) d->fast_find(d, fast, names, &r, (int) sizeof(r));
          }
          fclose(nf);
        }
        d->close(d, fast);
      }
      mspack_destroy_chm_decompressor(d);
      continue;
    }

    /* lookups */
    if ((fast = d->fast_open(d, argv[a]))) {
      for (f = chm->files; f; f = f->next) {
        bad += lookup(d, chm, fast, f->filename, "fast_open");
        bad += lookup(d, chm, chm, f->filename, "open");
      }
      snprintf(names, sizeof(names), "%s.names", argv[a]);
      if ((nf = fopen(names, "r"))) {
        while (fgets(names, sizeof(names), nf)) {
          names[strcspn(names, "\r\n")] = 0;
          if (!names[0]) continue;
          bad += lookup(d, chm, fast, names, "fast_open");
          bad += lookup(d, chm, chm, names, "open");
        }
        fclose(nf);
      }
      d->close(d, fast);
    }
    printf("  lookups: %d mismatch(es)\n", bad);

    /* extraction: listing order, then content offset order */
    for (f = chm->files; f; f = f->next) n++;
    list = malloc(sizeof(*list) * (n + 1));
    h1 = malloc(sizeof(*h1) * (n + 1));
    n1 = malloc(sizeof(*n1) * (n + 1));
    nm = malloc(sizeof(*nm) * (n + 1));
    i = 0; for (f = chm->files; f; f = f->next) { nm[i] = strdup(f->filename); list[i++] = f; }

    rd_bytes = 0;
    for (i = 0; i < n; i++) {
      last_h = last_n = 0;
      if (d->extract(d, list[i], "out")) err1++;
      h1[i] = last_h; n1[i] = last_n;
    }
    bytes_listing = rd_bytes;
    d->close(d, chm);

    /* reopen so the second pass starts from a clean state */
    chm = d->open(d, argv[a]);
    if (chm) {
      struct mschmd_file **list2 = malloc(sizeof(*list2) * (n + 1));
      int m = 0, diff = 0, j;
      for (f = chm->files; f; f = f->next) if (m < n) list2[m++] = f;
      qsort(list2, m, sizeof(*list2), by_offset);
      rd_bytes = 0;
      for (i = 0; i < m; i++) {
        last_h = last_n = 0;
        if (d->extract(d, list2[i], "out")) err2++;
        /* match by name against first pass */
        for (j = 0; j < n; j++) {
          if (!strcmp(nm[j], list2[i]->filename)) {
            if (h1[j] != last_h || n1[j] != last_n) diff++;
            break;
          }
        }
      }
      bytes_offset = rd_bytes;
      printf("  %d files, extract errors %d/%d, content differences %d\n", n, err1, err2, diff);
      printf("  bytes read: listing order %llu, offset order %llu (%.1fx)\n",
             bytes_listing, bytes_offset,
             bytes_offset ? (double) bytes_listing / (double) bytes_offset : 0.0);
      free(list2);
      d->close(d, chm);
    }
    for (i = 0; i < n; i++) free(nm[i]);
    free(nm); free(list); free(h1); free(n1);
    mspack_destroy_chm_decompressor(d);
  }
  return 0;
}
