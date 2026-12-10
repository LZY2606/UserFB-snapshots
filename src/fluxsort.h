// fluxsort 1.2.1.3 - Igor van den Hoven ivdhoven@gmail.com

#ifndef FLUXSORT_H
#define FLUXSORT_H

#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <stdint.h>
#include <string.h>

typedef int CMPFUNC (const void *a, const void *b);

//#define cmp(a,b) (*(a) > *(b))

#ifndef QUADSORT_H
  #include "quadsort.h"
#endif

// When sorting an array of 32/64 bit pointers, like a string array, QUAD_CACHE
// needs to be adjusted in quadsort.h and here for proper performance when
// sorting large arrays.

#ifdef cmp
  #define QUAD_CACHE 4294967295
#else
//#define QUAD_CACHE 131072
  #define QUAD_CACHE 262144
//#define QUAD_CACHE 524288
//#define QUAD_CACHE 4294967295
#endif

//////////////////////////////////////////////////////////
// ┌───────────────────────────────────────────────────┐//
// │       ██████┐ ██████┐    ██████┐ ██████┐████████┐ │//
// │       └────██┐└────██┐   ██┌──██┐└─██┌─┘└──██┌──┘ │//
// │        █████┌┘ █████┌┘   ██████┌┘  ██│     ██│    │//
// │        └───██┐██┌───┘    ██┌──██┐  ██│     ██│    │//
// │       ██████┌┘███████┐   ██████┌┘██████┐   ██│    │//
// │       └─────┘ └──────┘   └─────┘ └─────┘   └─┘    │//
// └───────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////

#define VAR int
#define FUNC(NAME) NAME##32

#include "fluxsort.c"

#undef VAR
#undef FUNC

// fluxsort_prim

#define VAR int
#define FUNC(NAME) NAME##_int32
#ifndef cmp
  #define cmp(a,b) (*(a) > *(b))
  #include "fluxsort.c"
  #undef cmp
#else
  #include "fluxsort.c"
#endif
#undef VAR
#undef FUNC

#define VAR unsigned int
#define FUNC(NAME) NAME##_uint32
#ifndef cmp
  #define cmp(a,b) (*(a) > *(b))
  #include "fluxsort.c"
  #undef cmp
#else
  #include "fluxsort.c"
#endif
#undef VAR
#undef FUNC

//////////////////////////////////////////////////////////
// ┌───────────────────────────────────────────────────┐//
// │        █████┐ ██┐  ██┐   ██████┐ ██████┐████████┐ │//
// │       ██┌───┘ ██│  ██│   ██┌──██┐└─██┌─┘└──██┌──┘ │//
// │       ██████┐ ███████│   ██████┌┘  ██│     ██│    │//
// │       ██┌──██┐└────██│   ██┌──██┐  ██│     ██│    │//
// │       └█████┌┘     ██│   ██████┌┘██████┐   ██│    │//
// │        └────┘      └─┘   └─────┘ └─────┘   └─┘    │//
// └───────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////

#define VAR long long
#define FUNC(NAME) NAME##64

#include "fluxsort.c"

#undef VAR
#undef FUNC

// fluxsort_prim

#define VAR long long
#define FUNC(NAME) NAME##_int64
#ifndef cmp
  #define cmp(a,b) (*(a) > *(b))
  #include "fluxsort.c"
  #undef cmp
#else
  #include "fluxsort.c"
#endif
#undef VAR
#undef FUNC

#define VAR unsigned long long
#define FUNC(NAME) NAME##_uint64
#ifndef cmp
  #define cmp(a,b) (*(a) > *(b))
  #include "fluxsort.c"
  #undef cmp
#else
  #include "fluxsort.c"
#endif
#undef VAR
#undef FUNC

// This section is outside of 32/64 bit pointer territory, so no cache checks
// necessary, unless sorting 32+ byte structures.

#undef QUAD_CACHE
#define QUAD_CACHE 4294967295

//////////////////////////////////////////////////////////
//┌────────────────────────────────────────────────────┐//
//│                █████┐    ██████┐ ██████┐████████┐  │//
//│               ██┌──██┐   ██┌──██┐└─██┌─┘└──██┌──┘  │//
//│               └█████┌┘   ██████┌┘  ██│     ██│     │//
//│               ██┌──██┐   ██┌──██┐  ██│     ██│     │//
//│               └█████┌┘   ██████┌┘██████┐   ██│     │//
//│                └────┘    └─────┘ └─────┘   └─┘     │//
//└────────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////

#define VAR char
#define FUNC(NAME) NAME##8

#include "fluxsort.c"

#undef VAR
#undef FUNC

//////////////////////////////////////////////////////////
//┌────────────────────────────────────────────────────┐//
//│           ▄██┐   █████┐    ██████┐ ██████┐████████┐│//
//│          ████│  ██┌───┘    ██┌──██┐└─██┌─┘└──██┌──┘│//
//│          └─██│  ██████┐    ██████┌┘  ██│     ██│   │//
//│            ██│  ██┌──██┐   ██┌──██┐  ██│     ██│   │//
//│          ██████┐└█████┌┘   ██████┌┘██████┐   ██│   │//
//│          └─────┘ └────┘    └─────┘ └─────┘   └─┘   │//
//└────────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////

#define VAR short
#define FUNC(NAME) NAME##16

#include "fluxsort.c"

#undef VAR
#undef FUNC



//////////////////////////////////////////////////////////
//┌────────────────────────────────────────────────────┐//
//│  ▄██┐  ██████┐  █████┐    ██████┐ ██████┐████████┐ │//
//│ ████│  └────██┐██┌──██┐   ██┌──██┐└─██┌─┘└──██┌──┘ │//
//│ └─██│   █████┌┘└█████┌┘   ██████┌┘  ██│     ██│    │//
//│   ██│  ██┌───┘ ██┌──██┐   ██┌──██┐  ██│     ██│    │//
//│ ██████┐███████┐└█████┌┘   ██████┌┘██████┐   ██│    │//
//│ └─────┘└──────┘ └────┘    └─────┘ └─────┘   └─┘    │//
//└────────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////

#if (DBL_MANT_DIG < LDBL_MANT_DIG)
  #define VAR long double
  #define FUNC(NAME) NAME##128
    #include "fluxsort.c"
  #undef VAR
  #undef FUNC
#endif

//////////////////////////////////////////////////////////////////////////
//┌────────────────────────────────────────────────────────────────────┐//
//│███████┐██┐     ██┐   ██┐██┐  ██┐███████┐ ██████┐ ██████┐ ████████┐ │//
//│██┌────┘██│     ██│   ██│└██┐██┌┘██┌────┘██┌───██┐██┌──██┐└──██┌──┘ │//
//│█████┐  ██│     ██│   ██│ └███┌┘ ███████┐██│   ██│██████┌┘   ██│    │//
//│██┌──┘  ██│     ██│   ██│ ██┌██┐ └────██│██│   ██│██┌──██┐   ██│    │//
//│██│     ███████┐└██████┌┘██┌┘ ██┐███████│└██████┌┘██│  ██│   ██│    │//
//│└─┘     └──────┘ └─────┘ └─┘  └─┘└──────┘ └─────┘ └─┘  └─┘   └─┘    │//
//└────────────────────────────────────────────────────────────────────┘//
//////////////////////////////////////////////////////////////////////////

void fluxsort(void *array, size_t nmemb, size_t size, CMPFUNC *cmp)
{
	if (nmemb < 2)
	{
		return;
	}

	switch (size)
	{
		case sizeof(char):
			fluxsort8(array, nmemb, cmp);
			return;

		case sizeof(short):
			fluxsort16(array, nmemb, cmp);
			return;

		case sizeof(int):
			fluxsort32(array, nmemb, cmp);
			return;

		case sizeof(long long):
			fluxsort64(array, nmemb, cmp);
			return;
#if (DBL_MANT_DIG < LDBL_MANT_DIG)
		case sizeof(long double):
			fluxsort128(array, nmemb, cmp);
			return;
#endif

		default:
#if (DBL_MANT_DIG < LDBL_MANT_DIG)
			assert(size == sizeof(char) || size == sizeof(short) || size == sizeof(int) || size == sizeof(long long) || size == sizeof(long double));
#else
			assert(size == sizeof(char) || size == sizeof(short) || size == sizeof(int) || size == sizeof(long long));
#endif
	}
}

// This must match quadsort_prim()

void fluxsort_prim(void *array, size_t nmemb, size_t size)
{
	if (nmemb < 2)
	{
		return;
	}

	switch (size)
	{
		case 4:
			fluxsort_int32(array, nmemb, NULL);
			return;
		case 5:
			fluxsort_uint32(array, nmemb, NULL);
			return;
		case 8:
			fluxsort_int64(array, nmemb, NULL);
			return;
		case 9:
			fluxsort_uint64(array, nmemb, NULL);
			return;
		default:
			assert(size == sizeof(int) || size == sizeof(int) + 1 || size == sizeof(long long) || size == sizeof(long long) + 1);
			return;
	}
}

// Non-temporal record copy: on large arrays the random destination slots
// are not cached, and ordinary stores would first pull each cache line in
// for ownership (read-for-ownership) only to overwrite it.  Streaming
// stores bypass that traffic.  Misaligned or odd sized records fall back
// to a regular memcpy.

#if defined(__has_builtin) && __has_builtin(__builtin_nontemporal_store)
  #define FLUX_HAS_NONTEMPORAL 1
#else
  #define FLUX_HAS_NONTEMPORAL 0
#endif

static inline void flux_copy_record(char *dst, const char *src, size_t size)
{
#if FLUX_HAS_NONTEMPORAL
	if (((uintptr_t) dst & (sizeof(uint64_t) - 1)) == 0 && (size & (sizeof(uint64_t) - 1)) == 0)
	{
		size_t i;

		for (i = 0 ; i < size ; i += sizeof(uint64_t))
		{
			uint64_t value;

			memcpy(&value, src + i, sizeof(uint64_t));
			__builtin_nontemporal_store(value, (uint64_t *) (dst + i));
		}
		return;
	}

	if (((uintptr_t) dst & (sizeof(uint32_t) - 1)) == 0 && (size & (sizeof(uint32_t) - 1)) == 0)
	{
		size_t i;

		for (i = 0 ; i < size ; i += sizeof(uint32_t))
		{
			uint32_t value;

			memcpy(&value, src + i, sizeof(uint32_t));
			__builtin_nontemporal_store(value, (uint32_t *) (dst + i));
		}
		return;
	}
#endif

	memcpy(dst, src, size);
}

// Apply a pointer permutation to the underlying record array in place.
// pti[index] points at the record that must end up at position index.
//
// The permutation is followed cycle by cycle, which needs only a single
// record sized scratch buffer; finished slots are marked with their own
// index.  The source indices are packed into the first half of the pti
// allocation itself, so no extra width sized buffer is required.  Each
// chain is software prefetched several records ahead, and on large arrays
// the records are written with streaming stores, to hide and avoid the
// read-for-ownership traffic caused by the random destination accesses.

#ifndef FLUX_PERMUTE_PREFETCH
  #define FLUX_PERMUTE_PREFETCH 12
#endif
#ifndef FLUX_NONTEMPORAL_LIMIT
  #define FLUX_NONTEMPORAL_LIMIT (1u << 18)
#endif
#ifndef FLUX_WRITE_PREFETCH
  #define FLUX_WRITE_PREFETCH 1
#endif

// Apply an index permutation to the record array in place.
// idx[destination] holds the source index of the record that belongs there.
//
// The permutation is followed cycle by cycle, needing only a single record
// sized scratch buffer; finished slots are marked with their own index.
// Each chain is software prefetched several records ahead, and on large
// arrays the records are written with streaming stores to avoid the
// read-for-ownership traffic caused by the random destination accesses.

static void flux_apply_idx(char *array, unsigned int *idx, size_t nmemb, size_t size)
{
	char *temp;
	size_t index, cur, next, lead;
	int depth;
	int streaming;

	temp = (char *) malloc(size);

	assert(temp != NULL);

	streaming = FLUX_HAS_NONTEMPORAL && nmemb >= FLUX_NONTEMPORAL_LIMIT;

	for (index = 0 ; index < nmemb ; index++)
	{
		if (idx[index] == index)
		{
			continue;
		}

		memcpy(temp, array + index * size, size);

		cur = index;
		next = idx[cur];

		// Establish a lookahead cursor running FLUX_PERMUTE_PREFETCH nodes
		// ahead of the working position on the same cycle.  It stays ahead
		// for the whole chain, so every entry it reads still holds its
		// original permutation value.  This prefetches at a constant number
		// of index loads per node instead of re-walking the chain depth.
		lead = next;

		for (depth = 0 ; depth < FLUX_PERMUTE_PREFETCH ; depth++)
		{
			lead = idx[lead];

			if (lead == index)
			{
				break;
			}
		}

		while (next != index)
		{
			// Record a fixed distance down the chain, so its load is in
			// flight well before the cycle reaches it.
			__builtin_prefetch(array + lead * size, 0, 0);

			if (streaming)
			{
#if FLUX_WRITE_PREFETCH
				// Bring the destination cache line in for writing ahead of
				// the streaming store, so its ownership request overlaps
				// with the source load rather than stalling on it.
				__builtin_prefetch(array + cur * size, 1, 0);
#endif
				flux_copy_record(array + cur * size, array + next * size, size);
			}
			else
			{
				memcpy(array + cur * size, array + next * size, size);
			}

			idx[cur] = (unsigned int) cur;
			cur = next;
			next = idx[cur];

			if (lead != index)
			{
				lead = idx[lead];
			}
		}

		if (streaming)
		{
			flux_copy_record(array + cur * size, temp, size);
		}
		else
		{
			memcpy(array + cur * size, temp, size);
		}

		idx[cur] = (unsigned int) cur;
	}

#if FLUX_HAS_NONTEMPORAL
	if (streaming)
	{
		// Order the streaming stores before the caller reads the array.
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
	}
#endif

	free(temp);
}

// Pointer permutation fallback, used by the regular comparison sort path.
// pti[destination] points at the source record.

static void flux_permute_size(char *array, char **pti, size_t nmemb, size_t size)
{
	char *temp;
	size_t index, cur, next;

	temp = (char *) malloc(size);

	assert(temp != NULL);

	if (nmemb > UINT_MAX)
	{
		// Arrays that cannot be indexed with 32 bit indices follow the
		// cycles directly through the pointer permutation.
		for (index = 0 ; index < nmemb ; index++)
		{
			if (pti[index] == array + index * size)
			{
				continue;
			}

			memcpy(temp, array + index * size, size);

			cur = index;

			while (1)
			{
				next = (size_t) (pti[cur] - array) / size;
				pti[cur] = array + cur * size;

				if (next == index)
				{
					memcpy(array + cur * size, temp, size);
					break;
				}

				memcpy(array + cur * size, array + next * size, size);
				cur = next;
			}
		}

		free(temp);
		return;
	}

	unsigned int *idx = (unsigned int *) pti;

	// Pack the source indices into the pointer allocation itself.  The
	// 4 byte slot for index i only overlaps pointer entries at or below i,
	// all of which have already been read, so the conversion is in place
	// and needs no extra allocation.
	for (index = 0 ; index < nmemb ; index++)
	{
		idx[index] = (unsigned int) ((pti[index] - array) / size);
	}

	flux_apply_idx(array, idx, nmemb, size);

	free(temp);
}

#undef FLUX_PERMUTE_PREFETCH
#undef FLUX_NONTEMPORAL_LIMIT

// Sort arrays of structures, the comparison function must be by reference.
//
// Low-cardinality fast path: columns such as order status, region or
// currency only take a handful of distinct values, and a comparison based
// sort then spends nearly all its comparator calls on equal keys.  A
// representative sample is checked first; when the key domain turns out
// small the records are grouped by key with a stable counting pass, which
// costs about one comparison per record plus a few for the sample, and the
// equal-key ordering comes from the stable distribution itself.  The result
// is an index permutation applied directly to the records.  Data without a
// small key domain follows the original fluxsort pointer sort unchanged.
//
// The only width sized allocation is a single record scratch buffer, so
// the auxiliary heap peak stays at a few bytes per record, independent of
// how wide the records are.

#define FLUX_LC_SAMPLE_MAX 4096
#define FLUX_LC_DOMAIN_CAP 128
#define FLUX_LC_ACCEPT      96

void fluxsort_size(void *array, size_t nmemb, size_t size, CMPFUNC *cmp)
{
	char **pti, *pta;
	size_t index;

	if (nmemb < 2)
	{
		return;
	}

	pta = (char *) array;

	// Low-cardinality fast path, attempted directly on the records so the
	// pointer array is never allocated when it applies.  It needs 32 bit
	// record indices and 64 bit pointers for the sample representation.
	if (sizeof(size_t) == 8 && nmemb <= UINT_MAX)
	{
		char *sample[FLUX_LC_DOMAIN_CAP];
		size_t sample_n = nmemb < FLUX_LC_SAMPLE_MAX ? nmemb : FLUX_LC_SAMPLE_MAX;
		size_t stride = nmemb / sample_n;
		size_t distinct = 0, scanned;

		if (stride == 0)
		{
			stride = 1;
		}

		// Fixed-stride sample with a mixed starting offset so ordered and
		// segmented inputs are judged as reliably as shuffled ones.
		size_t si = (size_t) ((nmemb * 2654435761u) % nmemb);

		for (scanned = 0 ; scanned < sample_n ; scanned++)
		{
			char *cur = pta + si * size;
			size_t j;

			for (j = 0 ; j < distinct ; j++)
			{
				if (cmp(&cur, &sample[j]) == 0)
				{
					break;
				}
			}

			if (j == distinct)
			{
				if (distinct == FLUX_LC_DOMAIN_CAP)
				{
					break;
				}
				sample[distinct++] = cur;
			}

			si += stride;

			if (si >= nmemb)
			{
				si -= nmemb;
			}
		}

		if (scanned == sample_n && distinct <= FLUX_LC_ACCEPT)
		{
			// Order the representative keys so the buckets come out sorted.
			size_t a, b;

			for (a = 1 ; a < distinct ; a++)
			{
				char *key = sample[a];

				for (b = a ; b && cmp(&key, &sample[b - 1]) < 0 ; b--)
				{
					sample[b] = sample[b - 1];
				}
				sample[b] = key;
			}

			unsigned short *ranks = (unsigned short *) malloc(nmemb * sizeof(unsigned short));
			unsigned int *perm = (unsigned int *) malloc(nmemb * sizeof(unsigned int));
			size_t *counts = (size_t *) calloc(distinct + 1, sizeof(size_t));

			if (ranks != NULL && perm != NULL && counts != NULL)
			{
				size_t j;
				int complete = 1;

				// One full classification pass over the records.  Tiny
				// domains are probed linearly, where skew toward a few keys
				// pays off, while larger domains use binary search.  A key
				// missing from the sample means the domain was
				// underestimated, bail out to the regular sort.
				for (index = 0 ; index < nmemb ; index++)
				{
					char *cur = pta + index * size;

					if (distinct <= 16)
					{
						for (j = 0 ; j < distinct ; j++)
						{
							if (cmp(&cur, &sample[j]) == 0)
							{
								break;
							}
						}
					}
					else
					{
						size_t lo = 0, hi = distinct;

						while (lo < hi)
						{
							j = lo + (hi - lo) / 2;

							if (cmp(&cur, &sample[j]) > 0)
							{
								lo = j + 1;
							}
							else
							{
								hi = j;
							}
						}

						j = lo;

						if (j == distinct || cmp(&cur, &sample[j]) != 0)
						{
							j = distinct;
						}
					}

					if (j == distinct)
					{
						complete = 0;
						break;
					}

					ranks[index] = (unsigned short) j;
					counts[j + 1]++;
				}

				if (complete)
				{
					// Prefix sums turn the counts into bucket offsets.
					for (index = 1 ; index <= distinct ; index++)
					{
						counts[index] += counts[index - 1];
					}

					// Stable distribution: equal-key records keep their
					// original relative order within every bucket, so no
					// further sorting of the buckets is required.
					for (index = 0 ; index < nmemb ; index++)
					{
						j = ranks[index];
						perm[counts[j]++] = (unsigned int) index;
					}

					free(ranks);
					free(counts);

					// The auxiliary heap at this point is just the index
					// permutation plus a single record scratch buffer.
					flux_apply_idx(pta, perm, nmemb, size);

					free(perm);
					return;
				}
			}

			free(ranks);
			free(perm);
			free(counts);
		}
	}

	// Generic path: the original stable fluxsort pointer sort.
	pti = (char **) malloc(nmemb * sizeof(char *));

	assert(pti != NULL);

	if (pti == NULL)
	{
		return;
	}

	{
		size_t offset;

		for (index = offset = 0 ; index < nmemb ; index++)
		{
			pti[index] = pta + offset;

			offset += size;
		}
	}

	if (sizeof(size_t) == 4)
	{
		fluxsort32(pti, nmemb, cmp);
	}
	else
	{
		fluxsort64(pti, nmemb, cmp);
	}

	flux_permute_size(pta, pti, nmemb, size);

	free(pti);
}

#undef FLUX_LC_SAMPLE_MAX
#undef FLUX_LC_DOMAIN_CAP
#undef FLUX_LC_ACCEPT
#undef FLUX_WRITE_PREFETCH
#undef FLUX_PERMUTE_PREFETCH
#undef FLUX_NONTEMPORAL_LIMIT
#undef FLUX_HAS_NONTEMPORAL

#undef QUAD_CACHE

#endif
