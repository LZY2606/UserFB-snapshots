/*
 *
 * honggfuzz - Bounded per-thread comparison trace for differential coloring
 * ------------------------------------------------------------------------
 *
 * Target-library side of the color-cmp path. The real integer comparison
 * hooks in instrument.c call hf_color_recordCmp() for every 1/2/4/8 byte
 * comparison (both __sanitizer_cov_trace_cmpN and
 * __sanitizer_cov_trace_const_cmpN, plus the explicit-PC entries).
 *
 * Recording is a side channel: when the arena is not armed the entry is a
 * single branch and the legacy coverage/cmp-map behavior is untouched.
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may
 * not use this file except in compliance with the License. You may
 * obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 */

#include "libhfuzz/colortrace.h"

#include <pthread.h>
#include <string.h>

#include "libhfcommon/common.h"

#if !defined(__CYGWIN__)
__attribute__((visibility("hidden")))
#endif
__attribute__((used)) const char* const LIBHFUZZ_module_colortrace = "LIBHFUZZ_module_colortrace";

/*
 * Process-wide arena. In the offline regression link the parent scheduler
 * (colorcmp.c) and the target hooks share this exact instance, which keeps
 * the "target library <-> parent structure version" check exercisable in
 * one binary. In a split deployment the same layout is mapped shared.
 */
static hf_color_arena_t hf_color_arena_storage;

/* Logical slot bound by the current worker thread; -1 = unbound. */
static __thread int tls_hf_color_slot = HF_COLOR_SLOT_UNBOUND;

static void hf_color_arena_init(hf_color_arena_t* ar) {
    memset(ar, 0, sizeof(*ar));
    ar->magic      = HF_COLOR_MAGIC;
    ar->version    = HF_COLOR_VERSION;
    ar->arena_size = (uint32_t)sizeof(hf_color_arena_t);
    ar->slots_max  = HF_COLOR_SLOTS_MAX;
    ar->recs_max   = HF_COLOR_RECS_PER_SLOT;
    ar->main_tid   = (uintptr_t)pthread_self();
}

static void hf_color_arena_init_once(void) {
    hf_color_arena_init(&hf_color_arena_storage);
}

hf_color_arena_t* hf_color_arena_get(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, hf_color_arena_init_once);
    return &hf_color_arena_storage;
}

bool hf_color_arena_compatible(const hf_color_arena_t* ar) {
    if (ar == NULL) {
        return false;
    }
    if (ar->magic != HF_COLOR_MAGIC || ar->version != HF_COLOR_VERSION) {
        return false;
    }
    /* Exact layout match: a different build/address layout must not be
     * coerced into the same site ids. */
    if (ar->arena_size != (uint32_t)sizeof(hf_color_arena_t)) {
        return false;
    }
    if (ar->slots_max != HF_COLOR_SLOTS_MAX || ar->recs_max != HF_COLOR_RECS_PER_SLOT) {
        return false;
    }
    return true;
}

void hf_color_traceReset(void) {
    hf_color_arena_t* ar = hf_color_arena_get();
    hf_color_arena_init(ar);
    tls_hf_color_slot = HF_COLOR_SLOT_UNBOUND;
}

void hf_color_roundBegin(void) {
    hf_color_arena_t* ar = hf_color_arena_get();
    /* Bindings (logical/bound/owner) are stable across rounds; only the
     * per-round sequences and validity flags are cleared. */
    for (uint32_t i = 0; i < HF_COLOR_SLOTS_MAX; i++) {
        hf_color_slot_t* s = &ar->slots[i];
        s->count     = 0;
        s->overflow  = 0;
        s->collision = 0;
    }
    __atomic_store_n(&ar->unbound_seen, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&ar->slot_collision, 0U, __ATOMIC_RELAXED);
    ar->round_id++;
    ar->armed = 1;
}

void hf_color_roundBoundary(void) {
    hf_color_arena_t* ar = hf_color_arena_get();
    if (!ar->armed) {
        return;
    }
    /* Persistent loop: one LLVMFuzzerTestOneInput() call is one round. */
    for (uint32_t i = 0; i < HF_COLOR_SLOTS_MAX; i++) {
        hf_color_slot_t* s = &ar->slots[i];
        s->count     = 0;
        s->overflow  = 0;
        s->collision = 0;
    }
    __atomic_store_n(&ar->unbound_seen, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&ar->slot_collision, 0U, __ATOMIC_RELAXED);
    ar->round_id++;
}

uint32_t hf_color_roundEnd(void) {
    hf_color_arena_t* ar = hf_color_arena_get();
    ar->armed = 0;

    uint32_t mask = HF_COLOR_ROUND_OK;
    for (uint32_t i = 0; i < HF_COLOR_SLOTS_MAX; i++) {
        const hf_color_slot_t* s = &ar->slots[i];
        if (s->overflow) {
            mask |= HF_COLOR_ROUND_OVERFLOW;
        }
        if (s->collision) {
            mask |= HF_COLOR_ROUND_SLOT;
        }
        if (s->count > HF_COLOR_RECS_PER_SLOT) {
            mask |= HF_COLOR_ROUND_OVERFLOW;
        }
    }
    if (__atomic_load_n(&ar->unbound_seen, __ATOMIC_RELAXED)) {
        mask |= HF_COLOR_ROUND_UNBOUND;
    }
    if (__atomic_load_n(&ar->slot_collision, __ATOMIC_RELAXED)) {
        mask |= HF_COLOR_ROUND_SLOT;
    }
    return mask;
}

bool hf_color_bindThread(uint32_t logical) {
    if (logical < HF_COLOR_SLOT_MAIN + 1U || logical >= HF_COLOR_SLOTS_MAX) {
        return false;
    }
    hf_color_arena_t* ar = hf_color_arena_get();
    hf_color_slot_t*     s = &ar->slots[logical];
    uintptr_t            self = (uintptr_t)pthread_self();

    if (s->bound && s->owner != self) {
        /* Two threads tried to share one stable slot: never mix sequences. */
        s->collision = 1;
        __atomic_store_n(&ar->slot_collision, 1U, __ATOMIC_RELAXED);
        return false;
    }
    s->logical = logical;
    s->bound   = 1;
    s->owner   = self;
    tls_hf_color_slot = (int)logical;
    return true;
}

void hf_color_recordCmp(uintptr_t pc, uint32_t width, uint64_t a, uint64_t b) {
    hf_color_arena_t* ar = hf_color_arena_get();
    if (!ar->armed) {
        return;
    }

    int slotId = tls_hf_color_slot;
    if (slotId == HF_COLOR_SLOT_UNBOUND) {
        /* The library constructor runs on the main thread, so its pthread
         * id is the stable default slot 0 owner. */
        if ((uintptr_t)pthread_self() == ar->main_tid) {
            slotId = (int)HF_COLOR_SLOT_MAIN;
        } else {
            /* An unbound worker appearing during a probe invalidates it. */
            __atomic_store_n(&ar->unbound_seen, 1U, __ATOMIC_RELAXED);
            return;
        }
    }
    if (slotId < 0 || (uint32_t)slotId >= HF_COLOR_SLOTS_MAX) {
        __atomic_store_n(&ar->slot_collision, 1U, __ATOMIC_RELAXED);
        return;
    }

    hf_color_slot_t* s = &ar->slots[slotId];
    uintptr_t        self = (uintptr_t)pthread_self();
    if (s->bound && s->owner != self) {
        s->collision = 1;
        __atomic_store_n(&ar->slot_collision, 1U, __ATOMIC_RELAXED);
        return;
    }

    if (s->count >= HF_COLOR_RECS_PER_SLOT) {
        /* Bounded sequence exhausted: flag the round, never keep a prefix
         * that could be mistaken for a complete trace. */
        s->overflow = 1;
        return;
    }

    /* Occurrence ordinal of this exact (pc, width) site within the round
     * and slot. Records are appended in execution order, so scanning the
     * bounded slot gives the stable per-site sequence number. */
    uint32_t seq = 1;
    for (uint32_t i = 0; i < s->count; i++) {
        if (s->recs[i].pc == pc && s->recs[i].width == width) {
            seq++;
        }
    }

    hf_color_rec_t* r = &s->recs[s->count++];
    r->pc    = pc;
    r->width = width;
    r->seq   = seq;
    r->a     = a;
    r->b     = b;
}
