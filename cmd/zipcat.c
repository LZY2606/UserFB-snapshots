/*
 * zipcat: stream entries of an archive to stdout in fixed-size windows using
 * zip_entry_noallocreadwithoffset, the way callers without a heap buffer for
 * the whole entry read large members.
 *
 *   zipcat [-w window] [-n] archive.zip [entry]
 *
 * -w  window size in bytes (default 65536)
 * -n  do not write data, only report per-entry byte counts and status
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zip.h>

static char *slurp(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  char *buf = NULL;
  long n;
  if (!f)
    return NULL;
  if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 ||
      fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return NULL;
  }
  buf = (char *)malloc((size_t)n + 1);
  if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
    free(buf);
    buf = NULL;
  }
  fclose(f);
  *size = (size_t)n;
  return buf;
}

static int cat_entry(struct zip_t *zip, char *win, size_t wsize, int quiet) {
  unsigned long long total = zip_entry_size(zip), off = 0;
  const char *name = zip_entry_name(zip);
  while (off < total) {
    ssize_t n = zip_entry_noallocreadwithoffset(zip, (size_t)off, wsize, win);
    if (n <= 0) {
      fprintf(stderr, "%s: read failed at %llu: %s\n", name, off,
              n < 0 ? zip_strerror((int)n) : "no data");
      return 1;
    }
    if (!quiet && fwrite(win, 1, (size_t)n, stdout) != (size_t)n)
      return 1;
    off += (unsigned long long)n;
  }
  if (quiet)
    fprintf(stderr, "%s: %llu bytes ok\n", name, off);
  return 0;
}

int main(int argc, char **argv) {
  size_t wsize = 65536, size = 0;
  int quiet = 0, i = 1, rc = 0;
  char *data, *win;
  struct zip_t *zip;
  int err = 0;

  while (i < argc && argv[i][0] == '-') {
    if (!strcmp(argv[i], "-w") && i + 1 < argc) {
      wsize = (size_t)strtoul(argv[++i], NULL, 10);
    } else if (!strcmp(argv[i], "-n")) {
      quiet = 1;
    } else {
      break;
    }
    i++;
  }
  if (i >= argc || wsize == 0) {
    fprintf(stderr, "usage: %s [-w window] [-n] archive.zip [entry]\n",
            argv[0]);
    return 2;
  }
  if (!(data = slurp(argv[i], &size))) {
    perror(argv[i]);
    return 2;
  }
  zip = zip_stream_openwitherror(data, size, 0, 'r', &err);
  if (!zip) {
    fprintf(stderr, "%s: %s\n", argv[i], zip_strerror(err));
    free(data);
    return 1;
  }
  win = (char *)malloc(wsize);
  if (!win) {
    zip_stream_close(zip);
    free(data);
    return 2;
  }
  if (i + 1 < argc) {
    if (zip_entry_open(zip, argv[i + 1]) != 0) {
      fprintf(stderr, "%s: no such entry\n", argv[i + 1]);
      rc = 1;
    } else {
      rc = cat_entry(zip, win, wsize, quiet);
      zip_entry_close(zip);
    }
  } else {
    ssize_t n = zip_entries_total(zip), k;
    for (k = 0; k < n; k++) {
      if (zip_entry_openbyindex(zip, (size_t)k) != 0) {
        fprintf(stderr, "entry %ld: cannot open\n", (long)k);
        rc = 1;
        continue;
      }
      if (!zip_entry_isdir(zip))
        rc |= cat_entry(zip, win, wsize, quiet);
      zip_entry_close(zip);
    }
  }
  free(win);
  zip_stream_close(zip);
  free(data);
  return rc;
}
