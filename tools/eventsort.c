// Sort synthetic device event batches with quadsort and report how many times
// the comparator was called. Records are (timestamp id, arrival index) packed
// into 64 bits; the comparator only looks at the timestamp through a lookup
// table, the way the ingest service resolves keys.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "quadsort.h"

static unsigned long long calls;
static uint32_t *order_of;
static uint64_t state;

static uint64_t next_random(void)
{
	state ^= state << 13; state ^= state >> 7; state ^= state << 17;
	return state;
}

static int compare_events(const void *a, const void *b)
{
	uint32_t x = order_of[*(const uint64_t *) a >> 32];
	uint32_t y = order_of[*(const uint64_t *) b >> 32];

	calls++;
	return (x > y) - (x < y);
}

// mode 0: shuffled, 1: in order, 2: some devices behind,
// 3: some devices ahead, 4: some behind and some ahead
static void run(const char *label, size_t n, int mode, long per_10000, size_t same_ts, uint64_t seed)
{
	size_t span = n / same_ts + 1, i;
	uint64_t *ev = malloc(n * sizeof(uint64_t));
	uint32_t *key_of = malloc(span * sizeof(uint32_t));
	int stable = 1;

	state = seed;
	order_of = malloc(span * sizeof(uint32_t));

	for (i = 0 ; i < span ; i++) key_of[i] = (uint32_t) i;
	for (i = span ; i > 1 ; i--) { size_t j = next_random() % i; uint32_t t = key_of[i - 1]; key_of[i - 1] = key_of[j]; key_of[j] = t; }
	for (i = 0 ; i < span ; i++) order_of[key_of[i]] = (uint32_t) i;

	for (i = 0 ; i < n ; i++)
	{
		long ts = mode == 0 ? (long) (next_random() % span) : (long) (i / same_ts);

		if (mode >= 2 && (long) (next_random() % 10000) < per_10000)
		{
			long d = (long) (next_random() % span);
			int behind = mode == 2 || (mode == 4 && (next_random() & 1));

			ts = behind ? ts - d : ts + d;
			if (ts < 0) ts = 0;
			if (ts >= (long) span) ts = span - 1;
		}
		ev[i] = ((uint64_t) key_of[ts] << 32) | i;
	}

	calls = 0;
	quadsort(ev, n, sizeof(uint64_t), compare_events);

	for (i = 1 ; i < n ; i++)
	{
		uint32_t a = order_of[ev[i - 1] >> 32], b = order_of[ev[i] >> 32];

		if (a > b || (a == b && (uint32_t) ev[i - 1] > (uint32_t) ev[i]))
		{
			stable = 0;
			break;
		}
	}
	printf("%-28s %8zu records %10llu compares %6.2f per record  %s\n", label, n, calls, (double) calls / n, stable ? "ok" : "ORDER BROKEN");

	free(ev); free(key_of); free(order_of);
}

int main(void)
{
	run("shuffled", 200000, 0, 0, 1, 7);
	run("in order", 200000, 1, 0, 2, 7);
	run("0.2% devices behind", 200000, 2, 20, 2, 11);
	run("0.2% devices ahead", 200000, 3, 20, 2, 13);
	run("0.2% behind or ahead", 200000, 4, 20, 2, 17);
	run("0.5% behind or ahead", 150000, 4, 50, 3, 19);
	return 0;
}
