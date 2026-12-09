// SPDX-License-Identifier: 0BSD
//
// Test harness for the xzseek public API. Not part of the shipped library.
//
// Modes:
//   xzs_test seq   FILE REF WINDOW
//       Sequential full read with WINDOW-byte calls; compare every byte
//       against REF (a raw decompressed file). REF may be "-" to skip
//       comparison (only report the result).
//   xzs_test rand  FILE REF [N]
//       N deterministic random-offset reads (plus boundary probes) and
//       compare against REF.
//   xzs_test crand FILE [N]
//       Random reads on a file expected to be corrupt: every call must
//       return XZS_OK or XZS_ERR_CORRUPT.
//   xzs_test rss   FILE OFF:LEN [OFF:LEN ...]
//       Open once and perform the given reads in one process; prints a
//       checksum so the reads cannot be optimized away.

#include "xzseek.h"

#include <lzma.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double
cpu_now(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
		return -1.0;
	return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static long
rss_peak_bytes(void)
{
	struct rusage ru;
	if (getrusage(RUSAGE_SELF, &ru) != 0)
		return -1;
	/* On macOS/Darwin ru_maxrss is in bytes; on Linux it is KiB. */
	return ru.ru_maxrss;
}

static uint32_t
crc_buf(const uint8_t *p, size_t n, uint32_t crc)
{
	return lzma_crc32(p, n, crc);
}

static uint8_t *
read_file(const char *path, size_t *len_out)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		fprintf(stderr, "cannot open %s\n", path);
		return NULL;
	}
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
	long sz = ftell(f);
	if (sz < 0) { fclose(f); return NULL; }
	rewind(f);
	uint8_t *buf = malloc((size_t)sz > 0 ? (size_t)sz : 1);
	if (buf == NULL) { fclose(f); return NULL; }
	size_t off = 0;
	while (off < (size_t)sz) {
		size_t n = fread(buf + off, 1, (size_t)sz - off, f);
		if (n == 0) {
			fprintf(stderr, "short read %s\n", path);
			free(buf); fclose(f); return NULL;
		}
		off += n;
	}
	fclose(f);
	*len_out = (size_t)sz;
	return buf;
}

static int
mode_seq(int argc, char **argv)
{
	if (argc != 5) {
		fprintf(stderr, "usage: xzs_test seq FILE REF WINDOW\n");
		return 64;
	}
	const char *path = argv[2];
	const char *refpath = argv[3];
	size_t window = (size_t)strtoull(argv[4], NULL, 0);
	if (window == 0)
		window = 1;

	size_t ref_len = 0;
	uint8_t *ref = NULL;
	if (strcmp(refpath, "-") != 0) {
		ref = read_file(refpath, &ref_len);
		if (ref == NULL)
			return 65;
	}

	xzseek *z;
	int err = xzseek_open(&z, path);
	if (err != XZS_OK) {
		printf("SEQ_OPEN_ERR %d %s\n", err, xzseek_strerror(err));
		free(ref);
		return 10 + err;
	}

	uint8_t *buf = malloc(window);
	if (buf == NULL) {
		xzseek_close(z);
		free(ref);
		printf("SEQ_MEM\n");
		return 11;
	}

	uint64_t pos = 0;
	uint32_t crc = 0;
	size_t total = 0;
	int rc = 0;

	while (true) {
		size_t got = 0;
		err = xzseek_read(z, pos, buf, window, &got);
		if (err != XZS_OK) {
			printf("SEQ_READ_ERR at=%llu err=%d %s\n",
					(unsigned long long)pos, err,
					xzseek_strerror(err));
			rc = 10 + err;
			break;
		}
		if (got == 0)
			break;

		if (ref != NULL) {
			if (total + got > ref_len) {
				printf("SEQ_MISMATCH too long total=%zu ref=%zu\n",
						total + got, ref_len);
				rc = 40;
				break;
			}
			if (memcmp(buf, ref + total, got) != 0) {
				size_t i;
				for (i = 0; i < got; i++) {
					if (buf[i] != ref[total + i])
						break;
				}
				printf("SEQ_MISMATCH at=%zu chunk_off=%zu "
						"got=%02x ref=%02x\n",
						total, i,
						i < got ? buf[i] : 0,
						total + i < ref_len
							? ref[total + i] : 0);
				rc = 41;
				break;
			}
		}

		crc = crc_buf(buf, got, crc);
		total += got;
		pos += got;
	}

	if (rc == 0) {
		if (ref != NULL && total != ref_len) {
			printf("SEQ_LEN_MISMATCH got=%zu ref=%zu\n",
					total, ref_len);
			rc = 42;
		} else {
			printf("SEQ_OK total=%zu crc=%08x size_api=%llu\n",
					total, crc,
					(unsigned long long)xzseek_size(z));
		}
	}

	free(buf);
	free(ref);
	xzseek_close(z);
	return rc;
}

/* Deterministic xorshift PRNG. */
static uint64_t rng_state = 0x123456789abcdefULL;
static uint64_t
rng_next(void)
{
	uint64_t x = rng_state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	rng_state = x;
	return x;
}

static int
check_range(xzseek *z, const uint8_t *ref, size_t ref_len,
		uint64_t off, size_t len, uint8_t *buf)
{
	size_t got = 0;
	int err = xzseek_read(z, off, buf, len, &got);
	if (err != XZS_OK) {
		printf("RAND_READ_ERR off=%llu len=%zu err=%d %s\n",
				(unsigned long long)off, len, err,
				xzseek_strerror(err));
		return 50 + err;
	}

	size_t expect = 0;
	if (off < ref_len) {
		uint64_t avail = (uint64_t)ref_len - off;
		expect = len < avail ? len : (size_t)avail;
	}

	if (got != expect) {
		printf("RAND_GOT off=%llu len=%zu got=%zu expect=%zu\n",
				(unsigned long long)off, len, got, expect);
		return 51;
	}

	if (got > 0 && memcmp(buf, ref + off, got) != 0) {
		size_t i;
		for (i = 0; i < got; i++) {
			if (buf[i] != ref[off + i])
				break;
		}
		printf("RAND_DATA off=%llu len=%zu first_diff=%zu\n",
				(unsigned long long)off, len, i);
		return 52;
	}
	return 0;
}

static int
mode_rand(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: xzs_test rand FILE REF [N]\n");
		return 64;
	}
	const char *path = argv[2];
	const char *refpath = argv[3];
	unsigned iters = argc >= 5 ? (unsigned)strtoul(argv[4], NULL, 0) : 200;

	size_t ref_len = 0;
	uint8_t *ref = read_file(refpath, &ref_len);
	if (ref == NULL)
		return 65;

	xzseek *z;
	int err = xzseek_open(&z, path);
	if (err != XZS_OK) {
		printf("RAND_OPEN_ERR %d %s\n", err, xzseek_strerror(err));
		free(ref);
		return 10 + err;
	}

	size_t maxlen = 1u << 20;
	uint8_t *buf = malloc(maxlen);
	if (buf == NULL) { xzseek_close(z); free(ref); return 11; }

	int rc = 0;

	/* Boundary probes. */
	const uint64_t probes[] = {
		0, 1, 2, 3, 4, 7, 8, 15, 16, 31, 32, 63, 64, 127, 128,
		255, 256, 511, 512, 4095, 4096, 4097, 65535, 65536, 65537,
		ref_len ? (uint64_t)ref_len - 1 : 0,
		ref_len ? (uint64_t)ref_len : 0,
		ref_len ? (uint64_t)ref_len + 1 : 1,
	};
	for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
		size_t lens[] = { 1, 16, 64, 4096, 65536, 1u << 20 };
		for (size_t j = 0; j < sizeof(lens) / sizeof(lens[0]); j++) {
			if (lens[j] > maxlen)
				continue;
			rc = check_range(z, ref, ref_len, probes[i], lens[j], buf);
			if (rc)
				goto out;
		}
	}

	for (unsigned it = 0; it < iters; it++) {
		uint64_t off;
		if (ref_len > 0)
			off = rng_next() % ((uint64_t)ref_len + 2);
		else
			off = rng_next() % 16;
		size_t len = (size_t)(rng_next() % 131072) + 1;
		if (len > maxlen)
			len = maxlen;
		rc = check_range(z, ref, ref_len, off, len, buf);
		if (rc)
			goto out;

		/* Occasionally use a tiny buffer length. */
		if ((it & 3) == 0) {
			len = (size_t)(rng_next() % 8) + 1;
			rc = check_range(z, ref, ref_len, off, len, buf);
			if (rc)
				goto out;
		}
	}

	printf("RAND_OK iters=%u ref_len=%zu\n", iters, ref_len);
out:
	free(buf);
	free(ref);
	xzseek_close(z);
	return rc;
}

static int
mode_crand(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: xzs_test crand FILE [N]\n");
		return 64;
	}
	const char *path = argv[2];
	unsigned iters = argc >= 4 ? (unsigned)strtoul(argv[3], NULL, 0) : 100;

	xzseek *z;
	int err = xzseek_open(&z, path);
	if (err != XZS_OK) {
		/* Open-time CORRUPT is acceptable for a corrupt file. */
		printf("CRAND_OPEN err=%d %s\n", err, xzseek_strerror(err));
		return err == XZS_ERR_CORRUPT ? 0 : 20 + err;
	}

	uint8_t *buf = malloc(1 << 16);
	if (buf == NULL) { xzseek_close(z); return 11; }

	for (unsigned it = 0; it < iters; it++) {
		uint64_t off = rng_next() % (64ull << 20);
		size_t len = (size_t)(rng_next() % 65536) + 1;
		size_t got = 0;
		err = xzseek_read(z, off, buf, len, &got);
		if (err != XZS_OK && err != XZS_ERR_CORRUPT) {
			printf("CRAND_BADERR it=%u off=%llu err=%d %s\n",
					it, (unsigned long long)off, err,
					xzseek_strerror(err));
			free(buf);
			xzseek_close(z);
			return 30 + err;
		}
		if (err == XZS_OK && got > len) {
			printf("CRAND_GOT_OVERFLOW\n");
			free(buf);
			xzseek_close(z);
			return 31;
		}
	}

	printf("CRAND_OK iters=%u\n", iters);
	free(buf);
	xzseek_close(z);
	return 0;
}

static int
mode_rss(int argc, char **argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: xzs_test rss FILE OFF:LEN [OFF:LEN ...]\n");
		return 64;
	}
	xzseek *z;
	int err = xzseek_open(&z, argv[2]);
	if (err != XZS_OK) {
		printf("RSS_OPEN_ERR %d %s\n", err, xzseek_strerror(err));
		return 10 + err;
	}

	uint32_t crc = 0;
	for (int i = 3; i < argc; i++) {
		unsigned long long off = 0, len = 0;
		if (sscanf(argv[i], "%llu:%llu", &off, &len) != 2 || len == 0) {
			fprintf(stderr, "bad spec %s\n", argv[i]);
			xzseek_close(z);
			return 64;
		}
		uint8_t *buf = malloc((size_t)len);
		if (buf == NULL) {
			fprintf(stderr, "malloc %llu failed\n", len);
			xzseek_close(z);
			return 11;
		}
		size_t got = 0;
		err = xzseek_read(z, (uint64_t)off, buf, (size_t)len, &got);
		if (err != XZS_OK) {
			printf("RSS_READ_ERR spec=%s err=%d %s\n", argv[i],
					err, xzseek_strerror(err));
			free(buf);
			xzseek_close(z);
			return 10 + err;
		}
		crc = crc_buf(buf, got, crc);
		printf("RSS_READ off=%llu want=%llu got=%zu crc=%08x\n",
				off, len, got, crc);
		free(buf);
	}

	xzseek_close(z);
	printf("RSS_DONE crc=%08x\n", crc);
	printf("RSS_PEAK %ld\n", rss_peak_bytes());
	return 0;
}

/*
 * seqbench FILE WINDOW: sequential full read with CPU time and peak RSS.
 */
static int
mode_seqbench(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: xzs_test seqbench FILE WINDOW\n");
		return 64;
	}
	const char *path = argv[2];
	size_t window = (size_t)strtoull(argv[3], NULL, 0);
	if (window == 0)
		window = 1;

	xzseek *z;
	int err = xzseek_open(&z, path);
	if (err != XZS_OK) {
		printf("SEQ_BENCH_OPEN_ERR %d %s\n", err, xzseek_strerror(err));
		return 10 + err;
	}

	uint8_t *buf = malloc(window);
	if (buf == NULL) {
		xzseek_close(z);
		return 11;
	}

	uint64_t pos = 0;
	size_t total = 0;
	uint32_t crc = 0;
	const double t0 = cpu_now();

	for (;;) {
		size_t got = 0;
		err = xzseek_read(z, pos, buf, window, &got);
		if (err != XZS_OK) {
			printf("SEQ_BENCH_READ_ERR at=%llu err=%d %s\n",
					(unsigned long long)pos, err,
					xzseek_strerror(err));
			free(buf);
			xzseek_close(z);
			return 10 + err;
		}
		if (got == 0)
			break;
		crc = crc_buf(buf, got, crc);
		total += got;
		pos += got;
	}

	const double cpu = cpu_now() - t0;
	free(buf);
	xzseek_close(z);
	printf("SEQ_BENCH total=%zu crc=%08x cpu=%.4f rss_peak=%ld\n",
			total, crc, cpu, rss_peak_bytes());
	return 0;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr,
			"usage:\n"
			"  xzs_test seq FILE REF WINDOW\n"
			"  xzs_test rand FILE REF [N]\n"
			"  xzs_test crand FILE [N]\n"
			"  xzs_test rss FILE OFF:LEN [...]\n");
		return 2;
	}

	if (strcmp(argv[1], "seq") == 0)
		return mode_seq(argc, argv);
	if (strcmp(argv[1], "seqbench") == 0)
		return mode_seqbench(argc, argv);
	if (strcmp(argv[1], "rand") == 0)
		return mode_rand(argc, argv);
	if (strcmp(argv[1], "crand") == 0)
		return mode_crand(argc, argv);
	if (strcmp(argv[1], "rss") == 0)
		return mode_rss(argc, argv);

	fprintf(stderr, "unknown mode %s\n", argv[1]);
	return 2;
}
