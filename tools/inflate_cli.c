/*
 * inflate_cli - run files through the tinf entry points
 *
 *   inflate_cli FILE...          decode each file (.gz gzip, .zz zlib, else raw)
 *   inflate_cli --bench N FILE...  decode each .gz file N times, report MB/s
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tinf.h"

static unsigned char *load(const char *path, unsigned int *len)
{
	FILE *f = fopen(path, "rb");
	unsigned char *buf;
	long n;

	if (f == NULL) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	fseek(f, 0, SEEK_SET);
	buf = (unsigned char *) malloc(n ? (size_t) n : 1);
	if (buf != NULL && fread(buf, 1, (size_t) n, f) != (size_t) n) {
		free(buf);
		buf = NULL;
	}
	fclose(f);
	*len = (unsigned int) n;
	return buf;
}

static const char *base(const char *path)
{
	const char *p = strrchr(path, '/');
	return p ? p + 1 : path;
}

static int ends_with(const char *s, const char *suf)
{
	size_t a = strlen(s), b = strlen(suf);
	return a >= b && strcmp(s + a - b, suf) == 0;
}

static unsigned int gzip_isize(const unsigned char *p, unsigned int len)
{
	if (len < 4) {
		return 0;
	}
	p += len - 4;
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int) p[3] << 24);
}

static int decode(const char *path, unsigned char *src, unsigned int len,
                  unsigned char *dst, unsigned int *dlen)
{
	if (ends_with(path, ".gz")) {
		return tinf_gzip_uncompress(dst, dlen, src, len);
	}
	if (ends_with(path, ".zz")) {
		return tinf_zlib_uncompress(dst, dlen, src, len);
	}
	return tinf_uncompress(dst, dlen, src, len);
}

static const char *rcname(int rc)
{
	switch (rc) {
	case TINF_OK: return "TINF_OK";
	case TINF_DATA_ERROR: return "TINF_DATA_ERROR";
	case TINF_BUF_ERROR: return "TINF_BUF_ERROR";
	default: return "?";
	}
}

int main(int argc, char *argv[])
{
	int i, reps = 0;

	tinf_init();

	if (argc > 2 && strcmp(argv[1], "--bench") == 0) {
		reps = atoi(argv[2]);
		argv += 2;
		argc -= 2;
	}

	for (i = 1; i < argc; ++i) {
		unsigned int len, cap, dlen = 0;
		unsigned char *src = load(argv[i], &len), *dst;
		int rc = TINF_DATA_ERROR, r;

		if (src == NULL) {
			fprintf(stderr, "%s: cannot read\n", argv[i]);
			continue;
		}

		/* gzip carries its size; give raw/zlib streams 1 MiB */
		cap = ends_with(argv[i], ".gz") ? gzip_isize(src, len) : 1U << 20;
		dst = (unsigned char *) malloc(cap ? cap : 1);

		if (reps > 0) {
			clock_t t0 = clock();
			double sec;

			for (r = 0; r < reps; ++r) {
				dlen = cap;
				rc = decode(argv[i], src, len, dst, &dlen);
			}
			sec = (double) (clock() - t0) / CLOCKS_PER_SEC;
			printf("%-24s %s %u bytes x%d  %.1f MB/s\n", base(argv[i]), rcname(rc), dlen, reps,
			       sec > 0 ? (double) dlen * reps / sec / 1e6 : 0.0);
		}
		else {
			dlen = cap;
			rc = decode(argv[i], src, len, dst, &dlen);
			printf("%-24s %s %u bytes\n", base(argv[i]), rcname(rc), rc == TINF_OK ? dlen : 0);
		}
		fflush(stdout);
		free(src);
		free(dst);
	}

	return 0;
}
