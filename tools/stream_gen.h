#ifndef MSGPACK_TOOLS_STREAM_GEN_H
#define MSGPACK_TOOLS_STREAM_GEN_H
#include <stddef.h>
#include <stdint.h>
#include <msgpack.h>

typedef struct {
    char*   data;
    size_t  len;
    size_t* ends;      /* ends[i] = offset just past message i */
    size_t  count;
    size_t  largest;   /* largest single message in bytes */
} stream_t;

typedef struct { uint64_t s; } rng_t;
uint64_t rng_next(rng_t* r);
size_t   rng_range(rng_t* r, size_t lo, size_t hi); /* inclusive */

/* telemetry-like stream: nsmall small records, big[i] is the payload size of
 * a snapshot record inserted after record at[i]. */
void stream_build(stream_t* st, uint64_t seed, size_t nsmall,
                  const size_t* big, const size_t* at, size_t nbig);
void stream_free(stream_t* st);
/* 0 when obj re-encodes to exactly the bytes of message idx */
int  stream_check(const stream_t* st, size_t idx, const msgpack_object* obj);
#endif
