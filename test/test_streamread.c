#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zip.h>

#include "minunit.h"

#if defined(_WIN32) || defined(_WIN64)
#include <io.h>

#define MKTEMP _mktemp
#define UNLINK _unlink
#else
#define MKTEMP mkstemp
#define UNLINK unlink
#endif

#define L_TMPNAM 1024
#define BIGSIZE 300000
#define WINDOW 4096

static char ZIPNAME[L_TMPNAM + 1] = {0};
static const char *CORRUPT_ZIP = NULL;

static unsigned long rng_state = 99;
static unsigned long rng(void) {
  rng_state = rng_state * 6364136223846793005UL + 1442695040888963407UL;
  return rng_state >> 16;
}

static size_t dev_null_cb(void *arg, uint64_t offset, const void *buf,
                          size_t bufsize) {
  (void)arg;
  (void)offset;
  (void)buf;
  return bufsize;
}

void test_setup(void) {
  strncpy(ZIPNAME, "z-XXXXXX\0", L_TMPNAM);
  MKTEMP(ZIPNAME);
}

void test_teardown(void) { remove(ZIPNAME); }

/* builds an in-memory archive with one big entry, one empty entry and one
 * directory entry; level 0 makes the big entry stored */
static void build_archive(int level, char **out_stream, size_t *out_size,
                          unsigned char *expected) {
  char *stream = NULL;
  size_t size = 0, i;
  struct zip_t *zip = zip_stream_open(NULL, 0, level, 'w');
  mu_check(zip != NULL);

  for (i = 0; i < BIGSIZE; i++) {
    expected[i] = (unsigned char)(rng() & 0xFF);
  }

  mu_assert_int_eq(0, zip_entry_open(zip, "big.bin"));
  mu_assert_int_eq(0, zip_entry_write(zip, expected, BIGSIZE));
  mu_assert_int_eq(0, zip_entry_close(zip));

  mu_assert_int_eq(0, zip_entry_open(zip, "empty.txt"));
  mu_assert_int_eq(0, zip_entry_close(zip));

  mu_assert_int_eq(0, zip_entry_open(zip, "dir/"));
  mu_assert_int_eq(0, zip_entry_close(zip));

  mu_check(zip_stream_copy(zip, (void **)&stream, &size) > 0);
  *out_size = size;
  *out_stream = stream;
  zip_stream_close(zip);
}

/* reads an entry in windows at the given offsets and compares against the
 * expected bytes */
static void check_windows(struct zip_t *zip, const char *name,
                          const unsigned char *expected, size_t expected_size,
                          const size_t *offsets, size_t n_offsets) {
  unsigned char win[WINDOW];
  size_t i;

  mu_assert_int_eq(0, zip_entry_open(zip, name));
  mu_check(zip_entry_size(zip) == expected_size);
  for (i = 0; i < n_offsets; i++) {
    size_t off = offsets[i];
    size_t want = expected_size - off < WINDOW ? expected_size - off : WINDOW;
    ssize_t n = zip_entry_noallocreadwithoffset(zip, off, WINDOW, win);
    mu_check(n == (ssize_t)want);
    if (n <= 0) {
      break;
    }
    mu_check(memcmp(win, expected + off, (size_t)n) == 0);
  }
  mu_assert_int_eq(0, zip_entry_close(zip));
}

/* exercises one archive (deflate or stored) from memory and from file */
static void check_archive_roundtrip(int level) {
  unsigned char *expected = (unsigned char *)malloc(BIGSIZE);
  size_t size = 0;
  char *stream = NULL;
  struct zip_t *zip;
  size_t seq[2 * (BIGSIZE / WINDOW + 1)];
  size_t rnd[64];
  size_t i, nseq = 0;
  FILE *fp;

  build_archive(level, &stream, &size, expected);
  mu_check(stream != NULL);

  /* sequential window offsets, then the same offsets in reverse order */
  for (i = 0; i < BIGSIZE; i += WINDOW) {
    seq[nseq++] = i;
  }
  for (i = 0; i < BIGSIZE / WINDOW; i++) {
    seq[nseq++] = (BIGSIZE / WINDOW - 1 - i) * WINDOW;
  }
  /* random offsets */
  for (i = 0; i < 64; i++) {
    rnd[i] = (size_t)(rng() % BIGSIZE);
  }

  /* from memory */
  zip = zip_stream_open(stream, size, 0, 'r');
  mu_check(zip != NULL);
  mu_assert_int_eq(3, zip_entries_total(zip));

  /* reference whole read */
  {
    void *buf = NULL;
    size_t bufsize = 0;
    mu_assert_int_eq(0, zip_entry_open(zip, "big.bin"));
    mu_check(zip_entry_read(zip, &buf, &bufsize) == BIGSIZE);
    mu_check(bufsize == BIGSIZE);
    mu_check(memcmp(buf, expected, BIGSIZE) == 0);
    free(buf);
    mu_assert_int_eq(0, zip_entry_close(zip));
  }

  check_windows(zip, "big.bin", expected, BIGSIZE, seq, nseq);
  check_windows(zip, "big.bin", expected, BIGSIZE, rnd, 64);

  /* empty entry and directory entry */
  {
    unsigned char one;
    mu_assert_int_eq(0, zip_entry_open(zip, "empty.txt"));
    mu_check(zip_entry_size(zip) == 0);
    mu_check(zip_entry_noallocreadwithoffset(zip, 0, 1, &one) == ZIP_EINVAL);
    mu_assert_int_eq(0, zip_entry_close(zip));

    mu_assert_int_eq(0, zip_entry_open(zip, "dir/"));
    mu_check(zip_entry_isdir(zip) == 1);
    mu_check(zip_entry_noallocreadwithoffset(zip, 0, 1, &one) ==
             ZIP_EINVENTTYPE);
    mu_assert_int_eq(0, zip_entry_close(zip));
  }

  zip_stream_close(zip);

  /* from a file, sequential windows */
  fp = fopen(ZIPNAME, "wb");
  mu_check(fp != NULL);
  mu_check(fwrite(stream, 1, size, fp) == size);
  fclose(fp);

  zip = zip_open(ZIPNAME, 0, 'r');
  mu_check(zip != NULL);
  check_windows(zip, "big.bin", expected, BIGSIZE, seq, nseq);
  check_windows(zip, "big.bin", expected, BIGSIZE, rnd, 64);
  zip_close(zip);

  /* corrupt the central-directory CRC of big.bin: every read of the full
   * entry must now fail instead of returning CRC-mismatched data */
  {
    char *bad = (char *)malloc(size);
    char *p;
    memcpy(bad, stream, size);
    /* the central directory record sits at the tail; find the last
     * occurrence of the entry name there */
    p = bad + size - 7;
    while (p > bad && memcmp(p, "big.bin", 7) != 0) {
      p--;
    }
    mu_check(p > bad);
    /* CRC-32 sits 16 bytes into the 46-byte central header that precedes
     * the filename */
    p -= 30;
    p[0] = (char)(p[0] ^ 0xFF);

    zip = zip_stream_open(bad, size, 0, 'r');
    mu_check(zip != NULL);
    mu_assert_int_eq(0, zip_entry_open(zip, "big.bin"));
    {
      void *buf = NULL;
      size_t bufsize = 0;
      mu_check(zip_entry_read(zip, &buf, &bufsize) < 0);
      free(buf);
    }
    {
      unsigned char win[WINDOW];
      size_t off = 0;
      ssize_t n = 0;
      int failed = 0;
      while (off < BIGSIZE) {
        n = zip_entry_noallocreadwithoffset(zip, off, WINDOW, win);
        if (n < 0) {
          failed = 1;
          break;
        }
        off += (size_t)n;
      }
      mu_check(failed);
    }
    mu_assert_int_eq(0, zip_entry_close(zip));
    zip_stream_close(zip);
    free(bad);
  }

  free(stream);
  free(expected);
}

MU_TEST(test_deflate_windows) { check_archive_roundtrip(6); }

MU_TEST(test_stored_windows) { check_archive_roundtrip(0); }

/* the uploaded sample: inconsistent zip64 extra fields. Every read interface
 * must return an error, not crash and not return unchecked data. */
MU_TEST(test_corrupt_zip64_sample) {
  FILE *fp;
  long fsize;
  char *data;
  struct zip_t *zip;
  void *buf = NULL;
  size_t bufsize = 0;
  unsigned char win[WINDOW];

  mu_check(CORRUPT_ZIP != NULL);
  fp = fopen(CORRUPT_ZIP, "rb");
  mu_check(fp != NULL);
  mu_check(fseek(fp, 0, SEEK_END) == 0);
  fsize = ftell(fp);
  mu_check(fsize > 0);
  mu_check(fseek(fp, 0, SEEK_SET) == 0);
  data = (char *)malloc((size_t)fsize);
  mu_check(data != NULL);
  mu_check(fread(data, 1, (size_t)fsize, fp) == (size_t)fsize);
  fclose(fp);

  zip = zip_stream_open(data, (size_t)fsize, 0, 'r');
  mu_check(zip != NULL);
  mu_assert_int_eq(1, zip_entries_total(zip));
  mu_assert_int_eq(0, zip_entry_openbyindex(zip, 0));

  mu_check(zip_entry_read(zip, &buf, &bufsize) < 0);
  free(buf);
  buf = NULL;

  mu_check(zip_entry_noallocread(zip, win, sizeof(win)) < 0);
  mu_check(zip_entry_noallocreadwithoffset(zip, 0, sizeof(win), win) < 0);
  mu_check(zip_entry_extract(zip, dev_null_cb, NULL) != 0);

  mu_assert_int_eq(0, zip_entry_close(zip));
  zip_stream_close(zip);
  free(data);
}

MU_TEST_SUITE(test_streamread_suite) {
  MU_SUITE_CONFIGURE(&test_setup, &test_teardown);

  MU_RUN_TEST(test_deflate_windows);
  MU_RUN_TEST(test_stored_windows);
  MU_RUN_TEST(test_corrupt_zip64_sample);
}

#define UNUSED(x) (void)x

int main(int argc, char *argv[]) {
  if (argc > 1) {
    CORRUPT_ZIP = argv[1];
  } else {
    UNUSED(argc);
    UNUSED(argv);
  }

  MU_RUN_SUITE(test_streamread_suite);
  MU_REPORT();
  return MU_EXIT_CODE;
}
