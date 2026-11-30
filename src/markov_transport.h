#ifndef MARKOV_TRANSPORT_H
#define MARKOV_TRANSPORT_H

#include <stdint.h>

#include "vector.h"
#include "markov_medium.h"

// Axis-aligned box (world units) inside which the Markov medium is active.
// The box boundary is invisible: crossing it is not an event, consumes no
// bounce budget, and outside the box is vacuum.
struct MarkovBox {
    Vec lo, hi; // strictly positive length along every axis
};

// Singular point light for explicit lighting in Markov mode.  It has no
// area, so random continuations can never hit it and it is never confused
// with EMIT surfaces; its contribution scales as intensity / r^2.
struct MarkovPointLight {
    Vec position;
    Vec intensity; // finite, non-negative per channel
};

// Counters describing Markov-mode transport.  All counts start at zero.
struct MarkovStats {
    uint64_t collisions[2];     // real volume collisions, per phase
    uint64_t surfaceEvents;     // real surface events (including EMIT hits)
    uint64_t shadowQueries;     // point-light visibility queries
    uint64_t posteriorUpdates;  // conditional phase-posterior updates:
                                // one per sampled flight (collision or
                                // escape) plus one per invisible box entry
    MarkovStats();
};

#endif // MARKOV_TRANSPORT_H
