/*
 * tests/hooks.h -- test-only observation channel
 *
 * Included by the contract test *after* tests/lattice_model.h (which the
 * driver force-includes).  Only when LATTICE_CONTRACT_OBSERVE is defined
 * does this header provide read-only snapshots of the production
 * decoder's short-term state after each decoded frame.  Ordinary builds
 * never define the macro, so the production library gains no callback,
 * no extra state and no new symbol.
 *
 * The hooks are read-only: they copy fields out of a live gsm_state and
 * never feed anything back into it.  The expectations used by the
 * contract test are produced by tests/lattice_model.c, never by these
 * snapshots.
 */

#ifndef TESTS_HOOKS_H
#define TESTS_HOOKS_H

#include <string.h>

#include "private.h"
#include "gsm.h"

#ifdef LATTICE_CONTRACT_OBSERVE

struct lattice_observed {
    word    v[9];
    word    msr;
    word    LARpp_j[MODEL_LAR_COUNT];    /* history slot used as "previous" */
    word    LARpp_cur[MODEL_LAR_COUNT];  /* freshly decoded "current" slot */
    word    j;
};

/* Snapshot the short-term synthesis state following a decode.  Inside
 * Gsm_Short_Term_Synthesis_Filter, `S->j` is read as the current slot and
 * then toggled to select the previous slot, so on return:
 *   current (freshly decoded) = S->j ^ 1
 *   previous (history read)   = S->j
 */
static void lattice_observe(const struct gsm_state *S,
                            struct lattice_observed *out)
{
    int i;
    unsigned prev = (unsigned)(S->j & 1);
    unsigned cur = prev ^ 1u;

    memset(out, 0, sizeof(*out));
    for (i = 0; i < 9; ++i)
        out->v[i] = S->v[i];
    out->msr = S->msr;
    for (i = 0; i < MODEL_LAR_COUNT; ++i) {
        out->LARpp_j[i] = S->LARpp[prev][i];
        out->LARpp_cur[i] = S->LARpp[cur][i];
    }
    out->j = S->j;
}

#else /* LATTICE_CONTRACT_OBSERVE */

struct lattice_observed { int unused; };

#endif /* LATTICE_CONTRACT_OBSERVE */

#endif /* TESTS_HOOKS_H */
