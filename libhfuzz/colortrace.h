/*
 *
 * honggfuzz - Differential color-comparison trace protocol
 * ---------------------------------------------------------
 *
 * This header is shared between the target-side comparison hooks
 * (libhfuzz/colortrace.c, linked into the instrumented target library)
 * and the parent-side coloring scheduler (colorcmp.c).
 *
 * The structure layout is versioned: the parent refuses to enable the
 * coloring path unless magic/version/size of the arena exposed by the
 * target library match exactly. The legacy comparison-dictionary and
 * random-mutation paths are unaffected when coloring is not armed.
 *
 * The arena is a bounded, per-input-round sequence of integer comparison
 * records, one independent sequence per stable thread slot:
 *
 *   - slot 0 is the main thread's default slot;
 *   - every other thread must explicitly bind a logical id in 1..15
 *     (hf_color_bind_thread()) before its first comparison hook;
 *   - at most HF_COLOR_SLOTS_MAX slots and HF_COLOR_RECS_PER_SLOT records
 *     per slot exist; overflow / unbound-thread / slot-mixing flags make
 *     the whole round unusable for attribution.
 *
 * The layout promises PC identity only for builds with the same binary
 * and address layout. A version/size mismatch (or a changed layout) must
 * end the session instead of matching addresses across builds.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may
 * obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 */

#ifndef _HF_LIBHFUZZ_COLORTRACE_H_
#define _HF_LIBHFUZZ_COLORTRACE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HF_COLOR_MAGIC   0x48464331U /* 'HFC1' */
#define HF_COLOR_VERSION 1U

/* Maximum number of stable thread slots (logical ids 0..15). */
#define HF_COLOR_SLOTS_MAX 16U

/* Maximum number of comparison records kept per thread slot per round. */
#define HF_COLOR_RECS_PER_SLOT 4096U

/* Hard cap on target executions per coloring session (original included). */
#define HF_COLOR_SESSION_MAX_EXECS 64U

/* Logical slot used implicitly by the main thread. */
#define HF_COLOR_SLOT_MAIN 0U

/* TLS value marking a worker thread that has not bound a logical slot. */
#define HF_COLOR_SLOT_UNBOUND (-1)

/* Round validity bitmask returned by hf_color_roundEnd(). */
#define HF_COLOR_ROUND_OK       0x0U
#define HF_COLOR_ROUND_OVERFLOW 0x1U /* a slot exceeded 4096 records */
#define HF_COLOR_ROUND_UNBOUND  0x2U /* a non-main thread compared without binding */
#define HF_COLOR_ROUND_SLOT     0x4U /* slot id out of range or shared by threads */

/* One recorded integer comparison (trace_cmp / trace_const_cmp, width 1/2/4/8). */
typedef struct {
    uint64_t pc;    /* Full return address / hook PC, never hashed or truncated */
    uint64_t a;     /* Left operand, zero-extended to 64 bits */
    uint64_t b;     /* Right operand, zero-extended to 64 bits */
    uint32_t width; /* Operand width in bytes: 1, 2, 4 or 8 */
    uint32_t seq;   /* Occurrence ordinal of this (pc, width) within the round/slot */
} hf_color_rec_t;

typedef struct {
    uint32_t logical;  /* Stable logical slot id (0..15) */
    uint32_t bound;    /* 1 if this slot was explicitly bound (slot 0 is implicit) */
    uint32_t count;    /* Number of valid records currently stored */
    uint32_t overflow;/* Set once count would exceed HF_COLOR_RECS_PER_SLOT */
    uint32_t collision;/* Set if two threads used/owned the same slot */
    uint32_t _pad;
    uintptr_t owner;   /* pthread_t of the owning/binding thread (process-local) */
    hf_color_rec_t recs[HF_COLOR_RECS_PER_SLOT];
} hf_color_slot_t;

/*
 * Versioned trace arena. In the offline/test link this is a single static
 * instance in libhfuzz/colortrace.c shared with the parent scheduler; in a
 * split process deployment the same bytes are mapped shared between the
 * target library and the parent, and hf_color_arena_compatible() gates use.
 */
typedef struct {
    uint32_t magic;       /* HF_COLOR_MAGIC */
    uint32_t version;     /* HF_COLOR_VERSION */
    uint32_t arena_size; /* sizeof(hf_color_arena_t) of the producer */
    uint32_t slots_max;   /* HF_COLOR_SLOTS_MAX */
    uint32_t recs_max;    /* HF_COLOR_RECS_PER_SLOT */
    uint32_t armed;       /* Non-zero while a round is being recorded */
    uint32_t round_id;    /* Incremented on every round begin */
    uint32_t unbound_seen;
    uint32_t slot_collision;
    uint32_t _pad0;
    uintptr_t main_tid;   /* pthread_t of the thread that loaded the library */
    uint32_t reserved[4];
    hf_color_slot_t slots[HF_COLOR_SLOTS_MAX];
} hf_color_arena_t;

/* Return the process-wide target-side arena (always initialized). */
hf_color_arena_t* hf_color_arena_get(void);

/*
 * Structure-version gate used by the parent before enabling a session.
 * Returns true only when magic, version and exact layout size match.
 */
bool hf_color_arena_compatible(const hf_color_arena_t* arena);

/*
 * Begin a new input round: clear per-slot sequences and validity flags,
 * keep thread bindings, arm recording. Every round is independent.
 */
void hf_color_roundBegin(void);

/*
 * Input-round boundary used by the persistent target loop
 * (HonggfuzzRunOneInput): one LLVMFuzzerTestOneInput() call is one round.
 * No-op unless a coloring session has armed the arena (split-process probe
 * protocol); in the in-process scheduler the session brackets executions
 * with hf_color_roundBegin()/hf_color_roundEnd() directly.
 */
void hf_color_roundBoundary(void);

/*
 * End the current round: disarm recording and return the validity mask
 * (HF_COLOR_ROUND_*). A non-zero mask means the round must not be used
 * for attribution and no truncated prefix may produce candidates.
 */
uint32_t hf_color_roundEnd(void);

/*
 * Worker-thread entry point: bind the calling thread to logical slot
 * `logical` in 1..15. Returns false for an out-of-range id, an attempt to
 * take slot 0, or a slot already owned by another thread.
 */
bool hf_color_bindThread(uint32_t logical);

/*
 * Hook entry called from the real __sanitizer_cov_trace_cmp{1,2,4,8} and
 * __sanitizer_cov_trace_const_cmp{1,2,4,8} implementations (and the
 * explicit-PC hfuzz_trace_cmpN entries). Cheap no-op while unarmed.
 */
void hf_color_recordCmp(uintptr_t pc, uint32_t width, uint64_t a, uint64_t b);

/* Full reset of the arena and of the calling thread's TLS slot (tests/cancel). */
void hf_color_traceReset(void);

#endif /* _HF_LIBHFUZZ_COLORTRACE_H_ */
