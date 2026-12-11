/* Session table with periodic expiry, the way our gateway uses khash.
 *
 * A steady trickle of new sessions arrives; every few hundred arrivals an
 * expiry pass walks the whole table and drops sessions older than the TTL.
 * Once in a while a login storm arrives and is expired again a few minutes
 * later.  The program prints, per phase, how many sessions are alive, how big
 * the table is, how long an expiry pass takes and the lookup rate.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include "khash.h"

typedef struct {
	uint64_t created;
	uint32_t user, flags;
} session_t;

KHASH_MAP_INIT_INT64(sess, session_t)

static uint64_t rng_s = 0x2545F4914F6CDD1DULL;
static uint64_t rnd(void) { rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17; return rng_s; }
static uint64_t sid_of(uint64_t n) { return (n * 0xD1B54A32D192ED03ULL) ^ 0x5851F42D4C957F2DULL; }

static double now_us(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static uint64_t clock_tick, n_sessions;
static double sweep_us; static uint64_t sweeps;
static double lookup_us; static uint64_t lookups_done;

static void login(khash_t(sess) *h) {
	int ret;
	khint_t k = kh_put(sess, h, sid_of(n_sessions), &ret);
	if (ret < 0) { fprintf(stderr, "out of memory\n"); exit(1); }
	kh_val(h, k).created = clock_tick;
	kh_val(h, k).user = (uint32_t)rnd();
	kh_val(h, k).flags = 0;
	++n_sessions;
}

static void expire(khash_t(sess) *h, uint64_t ttl) {
	khint_t k;
	double t0 = now_us();
	for (k = kh_begin(h); k != kh_end(h); ++k)
		if (kh_exist(h, k) && kh_val(h, k).created + ttl < clock_tick)
			kh_del(sess, h, k);
	sweep_us += now_us() - t0; ++sweeps;
}

static void serve(khash_t(sess) *h, int n) {
	int i; double t0 = now_us();
	for (i = 0; i < n; ++i) {
		khint_t k = kh_get(sess, h, sid_of(rnd() % (n_sessions + 1000)));
		if (k != kh_end(h)) kh_val(h, k).flags++;
	}
	lookup_us += now_us() - t0; lookups_done += n;
}

static void report(khash_t(sess) *h, const char *phase) {
	double mib = (double)kh_n_buckets(h) * (sizeof(uint64_t) + sizeof(session_t)) / 1048576.0;
	printf("%-22s live=%-7u buckets=%-8u table=%7.2f MiB  expiry pass=%8.1f us  lookups=%6.2f M/s\n",
		phase, kh_size(h), kh_n_buckets(h), mib,
		sweeps ? sweep_us / sweeps : 0.0, lookup_us > 0 ? lookups_done / lookup_us : 0.0);
	sweep_us = lookup_us = 0; sweeps = lookups_done = 0;
}

static void steady(khash_t(sess) *h, uint64_t arrivals, uint64_t ttl) {
	uint64_t i;
	for (i = 1; i <= arrivals; ++i) {
		++clock_tick;
		login(h);
		serve(h, 4);
		if (i % 200 == 0) expire(h, ttl);
	}
}

int main(void) {
	khash_t(sess) *h = kh_init(sess);
	const uint64_t ttl = 6000;
	steady(h, 30000, ttl);
	report(h, "steady");
	{ uint64_t i; for (i = 0; i < 400000; ++i) { login(h); if (i % 8 == 0) serve(h, 1); } }
	report(h, "login storm");
	steady(h, 30000, ttl);
	report(h, "storm expired");
	steady(h, 60000, ttl);
	report(h, "later");
	kh_destroy(sess, h);
	return 0;
}
