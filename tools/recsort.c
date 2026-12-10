// recsort: sort synthetic 24-byte ledger records with fluxsort_size and
// report comparator calls and extra heap used during the sort.
//
// usage: recsort <records> <key-mode> <seed>
//   key-mode: status | region | user

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/resource.h>

static size_t heap_live, heap_peak;
static unsigned long long heap_calls;

static void *track_malloc(size_t size)
{
	size_t *p = (size_t *) malloc(size + 16);
	if (p == NULL) return NULL;
	p[0] = size; heap_live += size; heap_calls++;
	if (heap_live > heap_peak) heap_peak = heap_live;
	return (char *) p + 16;
}

static void track_free(void *ptr)
{
	if (ptr == NULL) return;
	size_t *p = (size_t *) ((char *) ptr - 16);
	heap_live -= p[0];
	free(p);
}

static void *track_calloc(size_t n, size_t size)
{
	void *p = track_malloc(n * size);
	if (p) memset(p, 0, n * size);
	return p;
}

static void *track_realloc(void *ptr, size_t size)
{
	if (ptr == NULL) return track_malloc(size);
	size_t old = ((size_t *) ((char *) ptr - 16))[0];
	void *p = track_malloc(size);
	if (p == NULL) return NULL;
	memcpy(p, ptr, old < size ? old : size);
	track_free(ptr);
	return p;
}

#define malloc(n) track_malloc(n)
#define calloc(n, s) track_calloc(n, s)
#define realloc(p, n) track_realloc(p, n)
#define free(p) track_free(p)

#include "../src/fluxsort.h"

#undef malloc
#undef calloc
#undef realloc
#undef free

typedef struct
{
	uint32_t key;
	uint32_t day;
	uint64_t order_id;
	uint64_t amount;
} record;

static unsigned long long cmp_calls;

static double cpu_seconds(void)
{
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
}

static int cmp_record(const void *a, const void *b)
{
	const record *x = *(const record * const *) a;
	const record *y = *(const record * const *) b;

	cmp_calls++;
	return (x->key > y->key) - (x->key < y->key);
}

static uint64_t rng_state;

static uint64_t rng(void)
{
	uint64_t z = (rng_state += 0x9E3779B97F4A7C15ULL);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
	return z ^ (z >> 31);
}

static uint32_t make_key(const char *mode)
{
	if (!strcmp(mode, "status"))
	{
		// 9 order states, heavily skewed toward "settled"
		static const unsigned w[9] = {52, 14, 9, 7, 6, 5, 4, 2, 1};
		unsigned r = rng() % 100, k = 0, acc = 0;
		for (k = 0 ; k < 8 ; k++) { acc += w[k]; if (r < acc) break; }
		return 100 + k;
	}
	if (!strcmp(mode, "region"))
	{
		return 1000 + (uint32_t) (rng() % 37);
	}
	return (uint32_t) rng();
}

int main(int argc, char **argv)
{
	if (argc != 4)
	{
		fprintf(stderr, "usage: %s <records> <status|region|user> <seed>\n", argv[0]);
		return 2;
	}
	size_t n = strtoull(argv[1], NULL, 10);
	const char *mode = argv[2];
	rng_state = strtoull(argv[3], NULL, 10);

	record *a = (record *) malloc(n * sizeof(record));
	if (a == NULL) { fprintf(stderr, "out of memory\n"); return 1; }

	for (size_t i = 0 ; i < n ; i++)
	{
		a[i].key = make_key(mode);
		a[i].day = (uint32_t) (rng() % 366);
		a[i].order_id = i;
		a[i].amount = rng() % 1000000;
	}

	heap_live = heap_peak = 0; heap_calls = 0; cmp_calls = 0;

	double t0 = cpu_seconds();
	fluxsort_size(a, n, sizeof(record), cmp_record);
	double t1 = cpu_seconds() - t0;

	size_t bad = 0;
	for (size_t i = 1 ; i < n ; i++)
	{
		if (a[i - 1].key > a[i].key || (a[i - 1].key == a[i].key && a[i - 1].order_id > a[i].order_id))
		{
			bad++;
		}
	}
	printf("%-7s records=%-8zu cmp/record=%6.2f  extra_heap/record=%6.2f B  sort_cpu=%7.1f ms  order=%s\n",
		mode, n, (double) cmp_calls / n, (double) heap_peak / n, t1 * 1000.0, bad ? "BROKEN" : "ok");
	free(a);
	return bad ? 1 : 0;
}
