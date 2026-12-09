/*
 * bench_safe - measure blz_depack and blz_depack_safe throughput on
 * generated sample data
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "brieflz.h"

static unsigned long rng_state = 12345;

static unsigned long
rng(void)
{
	rng_state = rng_state * 6364136223846793005ULL + 1442695040888963407ULL;
	return (unsigned long) (rng_state >> 33);
}

static void
make_sample(unsigned char *buf, unsigned long size, int kind)
{
	static const char *words[] = {
		"GET", "POST", "/api/v1/items", "/api/v2/users", "status=200",
		"status=404", "latency_ms=", "user_id=", "INFO", "WARN", "\n"
	};
	unsigned long i = 0;

	while (i < size) {
		if (kind == 0) {
			const char *w = words[rng() % 11];
			while (*w && i < size) { buf[i++] = (unsigned char) *w++; }
			if (i < size) { buf[i++] = (unsigned char) ('0' + rng() % 10); }
			if (i < size) { buf[i++] = ' '; }
		}
		else {
			unsigned long n = 1 + rng() % 200;
			unsigned char c = (unsigned char) rng();
			if (rng() % 3 == 0) {
				while (n-- && i < size) { buf[i++] = (unsigned char) rng(); }
			}
			else {
				while (n-- && i < size) { buf[i++] = c; }
			}
		}
	}
}

static double
now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int
main(void)
{
	const unsigned long size = 8UL << 20;
	int kind;

	for (kind = 0; kind < 2; ++kind) {
		unsigned char *data = malloc(size);
		unsigned char *packed = malloc(blz_max_packed_size(size));
		unsigned char *out = malloc(size);
		void *work = malloc(blz_workmem_size_level(size, 6));
		unsigned long psize, res = 0;
		double t, best_safe = 1e9, best_fast = 1e9;
		int i;

		make_sample(data, size, kind);
		psize = blz_pack_level(data, packed, size, work, 6);

		for (i = 0; i < 5; ++i) {
			t = now();
			res = blz_depack_safe(packed, psize, out, size);
			t = now() - t;
			if (t < best_safe) { best_safe = t; }

			t = now();
			blz_depack(packed, out, size);
			t = now() - t;
			if (t < best_fast) { best_fast = t; }
		}

		printf("%-6s %8lu -> %8lu  depack_safe %7.1f MB/s  depack %7.1f MB/s  %s\n",
		       kind == 0 ? "text" : "binary", size, psize,
		       size / best_safe / 1e6, size / best_fast / 1e6,
		       (res == size && memcmp(out, data, size) == 0) ? "ok" : "MISMATCH");

		free(data); free(packed); free(out); free(work);
	}

	return 0;
}
