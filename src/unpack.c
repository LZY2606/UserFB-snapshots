/*
 * MessagePack for C unpacking routine
 *
 * Copyright (C) 2008-2009 FURUHASHI Sadayuki
 *
 *    Distributed under the Boost Software License, Version 1.0.
 *    (See accompanying file LICENSE_1_0.txt or copy at
 *    http://www.boost.org/LICENSE_1_0.txt)
 */
#include "msgpack/unpack.h"
#include "msgpack/unpack_define.h"
#include "msgpack/util.h"
#include <stdlib.h>

#ifdef _msgpack_atomic_counter_header
#include _msgpack_atomic_counter_header
#endif


typedef struct {
    msgpack_zone** z;
    bool referenced;
} unpack_user;


#define msgpack_unpack_struct(name) \
    struct template ## name

#define msgpack_unpack_func(ret, name) \
    ret template ## name

#define msgpack_unpack_callback(name) \
    template_callback ## name

#define msgpack_unpack_object msgpack_object

#define msgpack_unpack_user unpack_user


struct template_context;
typedef struct template_context template_context;

static void template_init(template_context* ctx);

static msgpack_object template_data(template_context* ctx);

static int template_execute(
    template_context* ctx, const char* data, size_t len, size_t* off);


static inline msgpack_object template_callback_root(unpack_user* u)
{
    msgpack_object o;
    MSGPACK_UNUSED(u);
    o.type = MSGPACK_OBJECT_NIL;
    return o;
}

static inline int template_callback_uint8(unpack_user* u, uint8_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
    o->via.u64 = d;
    return 0;
}

static inline int template_callback_uint16(unpack_user* u, uint16_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
    o->via.u64 = d;
    return 0;
}

static inline int template_callback_uint32(unpack_user* u, uint32_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
    o->via.u64 = d;
    return 0;
}

static inline int template_callback_uint64(unpack_user* u, uint64_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
    o->via.u64 = d;
    return 0;
}

static inline int template_callback_int8(unpack_user* u, int8_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    if(d >= 0) {
        o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        o->via.u64 = (uint64_t)d;
        return 0;
    }
    else {
        o->type = MSGPACK_OBJECT_NEGATIVE_INTEGER;
        o->via.i64 = d;
        return 0;
    }
}

static inline int template_callback_int16(unpack_user* u, int16_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    if(d >= 0) {
        o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        o->via.u64 = (uint64_t)d;
        return 0;
    }
    else {
        o->type = MSGPACK_OBJECT_NEGATIVE_INTEGER;
        o->via.i64 = d;
        return 0;
    }
}

static inline int template_callback_int32(unpack_user* u, int32_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    if(d >= 0) {
        o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        o->via.u64 = (uint64_t)d;
        return 0;
    }
    else {
        o->type = MSGPACK_OBJECT_NEGATIVE_INTEGER;
        o->via.i64 = d;
        return 0;
    }
}

static inline int template_callback_int64(unpack_user* u, int64_t d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    if(d >= 0) {
        o->type = MSGPACK_OBJECT_POSITIVE_INTEGER;
        o->via.u64 = (uint64_t)d;
        return 0;
    }
    else {
        o->type = MSGPACK_OBJECT_NEGATIVE_INTEGER;
        o->via.i64 = d;
        return 0;
    }
}

static inline int template_callback_float(unpack_user* u, float d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_FLOAT32;
    o->via.f64 = d;
    return 0;
}

static inline int template_callback_double(unpack_user* u, double d, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_FLOAT64;
    o->via.f64 = d;
    return 0;
}

static inline int template_callback_nil(unpack_user* u, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_NIL;
    return 0;
}

static inline int template_callback_true(unpack_user* u, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_BOOLEAN;
    o->via.boolean = true;
    return 0;
}

static inline int template_callback_false(unpack_user* u, msgpack_object* o)
{
    MSGPACK_UNUSED(u);
    o->type = MSGPACK_OBJECT_BOOLEAN;
    o->via.boolean = false;
    return 0;
}

/*
 * Optional, compile-time hardening limits for the number of elements an
 * array, or key/value pairs a map, may declare before its backing store is
 * allocated. They bound the up-front allocation that a tiny message can
 * request: a 5-byte array32/map32 header (e.g. 0xdf 0xff 0xff 0xff 0xff) can
 * otherwise ask for ~100-200 GB before a single element byte is read, which
 * makes a resource-exhaustion attack very cheap (see issue #1013).
 *
 * Both default to 0, which means "no limit" and preserves the previous
 * behavior exactly: with the default the checks below compile out entirely.
 * Define them to a non-zero value at build time
 * (e.g. -DMSGPACK_UNPACK_ARRAY_LIMIT=1000000) to reject any array or map
 * whose declared element count exceeds the limit with
 * MSGPACK_UNPACK_PARSE_ERROR.
 */
#ifndef MSGPACK_UNPACK_ARRAY_LIMIT
#define MSGPACK_UNPACK_ARRAY_LIMIT 0
#endif
#ifndef MSGPACK_UNPACK_MAP_LIMIT
#define MSGPACK_UNPACK_MAP_LIMIT 0
#endif

static inline int template_callback_array(unpack_user* u, unsigned int n, msgpack_object* o)
{
    size_t size;
    // Let's leverage the fact that sizeof(msgpack_object) is a compile time constant
    // to check for int overflows.
    // Note - while n is constrained to 32-bit, the product of n * sizeof(msgpack_object)
    // might not be constrained to 4GB on 64-bit systems
#if SIZE_MAX == UINT_MAX
    if (n > SIZE_MAX/sizeof(msgpack_object))
        return MSGPACK_UNPACK_NOMEM_ERROR;
#endif

#if MSGPACK_UNPACK_ARRAY_LIMIT
    if (n > MSGPACK_UNPACK_ARRAY_LIMIT)
        return MSGPACK_UNPACK_PARSE_ERROR;
#endif

    o->type = MSGPACK_OBJECT_ARRAY;
    o->via.array.size = 0;

    size = n * sizeof(msgpack_object);

    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }

    // Unsure whether size = 0 should be an error, and if so, what to return
    o->via.array.ptr = (msgpack_object*)msgpack_zone_malloc(*u->z, size);
    if(o->via.array.ptr == NULL) { return MSGPACK_UNPACK_NOMEM_ERROR; }
    return 0;
}

static inline int template_callback_array_item(unpack_user* u, msgpack_object* c, msgpack_object o)
{
    MSGPACK_UNUSED(u);
#if defined(__GNUC__) && !defined(__clang__)
    memcpy(&c->via.array.ptr[c->via.array.size], &o, sizeof(msgpack_object));
#else  /* __GNUC__ && !__clang__ */
    c->via.array.ptr[c->via.array.size] = o;
#endif /* __GNUC__ && !__clang__ */
    ++c->via.array.size;
    return 0;
}

static inline int template_callback_map(unpack_user* u, unsigned int n, msgpack_object* o)
{
    size_t size;
    // Let's leverage the fact that sizeof(msgpack_object_kv) is a compile time constant
    // to check for int overflows
    // Note - while n is constrained to 32-bit, the product of n * sizeof(msgpack_object)
    // might not be constrained to 4GB on 64-bit systems

    // Note - this will always be false on 64-bit systems
#if SIZE_MAX == UINT_MAX
    if (n > SIZE_MAX/sizeof(msgpack_object_kv))
        return MSGPACK_UNPACK_NOMEM_ERROR;
#endif

#if MSGPACK_UNPACK_MAP_LIMIT
    if (n > MSGPACK_UNPACK_MAP_LIMIT)
        return MSGPACK_UNPACK_PARSE_ERROR;
#endif

    o->type = MSGPACK_OBJECT_MAP;
    o->via.map.size = 0;

    size = n * sizeof(msgpack_object_kv);

    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }

    // Should size = 0 be an error? If so, what error to return?
    o->via.map.ptr = (msgpack_object_kv*)msgpack_zone_malloc(*u->z, size);
    if(o->via.map.ptr == NULL) { return MSGPACK_UNPACK_NOMEM_ERROR; }
    return 0;
}

static inline int template_callback_map_item(unpack_user* u, msgpack_object* c, msgpack_object k, msgpack_object v)
{
    MSGPACK_UNUSED(u);
#if defined(__GNUC__) && !defined(__clang__)
    memcpy(&c->via.map.ptr[c->via.map.size].key, &k, sizeof(msgpack_object));
    memcpy(&c->via.map.ptr[c->via.map.size].val, &v, sizeof(msgpack_object));
#else  /* __GNUC__ && !__clang__ */
    c->via.map.ptr[c->via.map.size].key = k;
    c->via.map.ptr[c->via.map.size].val = v;
#endif /* __GNUC__ && !__clang__ */
    ++c->via.map.size;
    return 0;
}

static inline int template_callback_str(unpack_user* u, const char* b, const char* p, size_t l, msgpack_object* o)
{
    MSGPACK_UNUSED(b);
    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }
    o->type = MSGPACK_OBJECT_STR;
    o->via.str.ptr = p;
    o->via.str.size = (uint32_t)l;
    u->referenced = true;
    return 0;
}

static inline int template_callback_bin(unpack_user* u, const char* b, const char* p, size_t l, msgpack_object* o)
{
    MSGPACK_UNUSED(b);
    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }
    o->type = MSGPACK_OBJECT_BIN;
    o->via.bin.ptr = p;
    o->via.bin.size = (uint32_t)l;
    u->referenced = true;
    return 0;
}

static inline int template_callback_ext(unpack_user* u, const char* b, const char* p, size_t l, msgpack_object* o)
{
    MSGPACK_UNUSED(b);
    if (l == 0) {
        return MSGPACK_UNPACK_PARSE_ERROR;
    }
    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }
    o->type = MSGPACK_OBJECT_EXT;
    o->via.ext.type = *p;
    o->via.ext.ptr = p + 1;
    o->via.ext.size = (uint32_t)(l - 1);
    u->referenced = true;
    return 0;
}

#include "msgpack/unpack_template.h"


#define CTX_CAST(m) ((template_context*)(m))
#define CTX_REFERENCED(mpac) CTX_CAST((mpac)->ctx)->user.referenced

#define COUNTER_SIZE (sizeof(_msgpack_atomic_counter_t))

/* A record that still awaits more than this many bytes reserves the rest of
 * its payload up front, so a multi-megabyte payload is read straight into one
 * big enough buffer instead of being copied from a small buffer into
 * successively larger ones.  Smaller waits are left to the caller's own
 * reserve_buffer calls, keeping ordinary records free of extra allocations. */
#ifndef MSGPACK_UNPACKER_PREALLOC_THRESHOLD
#define MSGPACK_UNPACKER_PREALLOC_THRESHOLD (16*1024)
#endif

/* A single internal buffer never grows past this.  Real records are at most a
 * few tens of MiB; a length header claiming hundreds of MiB or several GiB is
 * either never going to arrive or never going to fit.  Refusing to grow for
 * such a claim keeps the peak heap bounded, and the record simply stays
 * incomplete (MSGPACK_UNPACK_CONTINUE) instead of failing. */
#ifndef MSGPACK_UNPACKER_MAX_BUFFER_SIZE
#define MSGPACK_UNPACKER_MAX_BUFFER_SIZE (32*1024*1024)
#endif

/* Extra room reserved along with a large awaited payload, so the appends that
 * deliver the rest of it all fit without a further grow: one grow per record,
 * not one per read. */
#ifndef MSGPACK_UNPACKER_PREALLOC_SLACK
#define MSGPACK_UNPACKER_PREALLOC_SLACK (64*1024)
#endif

/* Buffers at least this large that are mostly consumed are released rather
 * than kept around for the rest of the stream.  Without this, a buffer sized
 * for one snapshot would stay allocated while the next snapshot needs its own
 * buffer, doubling the peak.  The move only carries the (small) unparsed tail. */
#ifndef MSGPACK_UNPACKER_RECLAIM_THRESHOLD
#define MSGPACK_UNPACKER_RECLAIM_THRESHOLD (1024*1024)
#endif

static inline void init_count(void* buffer)
{
    *(volatile _msgpack_atomic_counter_t*)buffer = 1;
}

static inline void decr_count(void* buffer)
{
    // atomic if(--*(_msgpack_atomic_counter_t*)buffer == 0) { free(buffer); }
    if(_msgpack_sync_decr_and_fetch((volatile _msgpack_atomic_counter_t*)buffer) == 0) {
        free(buffer);
    }
}

static inline void incr_count(void* buffer)
{
    // atomic ++*(_msgpack_atomic_counter_t*)buffer;
    _msgpack_sync_incr_and_fetch((volatile _msgpack_atomic_counter_t*)buffer);
}

static inline _msgpack_atomic_counter_t get_count(void* buffer)
{
    return *(volatile _msgpack_atomic_counter_t*)buffer;
}

/* Total bytes the buffer can hold, including the counter header. */
static inline size_t unpacker_capacity(const msgpack_unpacker* mpac)
{
    return mpac->used + mpac->free;
}

/* Hands the live buffer to the current zone so the bytes already handed out of
 * it stay valid (and unchanged) for as long as the result is held.  Each pin
 * takes one reference; the zone's finalizer drops it on destruction.  Called
 * when a record completes: the buffer is not moved or replaced unless space is
 * needed later, so nothing is copied at that point. */
static bool unpacker_pin_buffer(msgpack_unpacker* mpac)
{
    if(!msgpack_zone_push_finalizer(mpac->z, decr_count, mpac->buffer)) {
        return false;
    }
    incr_count(mpac->buffer);
    CTX_REFERENCED(mpac) = false;
    return true;
}

/* Replaces the live buffer with a fresh one of `capacity` bytes, moving only
 * the unparsed tail, and drops the unpacker's reference to the old buffer.
 * The caller must hold the only reference (a pinned buffer is not reusable). */
static char* unpacker_rebuffered(msgpack_unpacker* mpac, size_t capacity)
{
    size_t not_parsed = mpac->used - mpac->off;
    char* tmp;

    if(capacity < not_parsed + COUNTER_SIZE) {
        capacity = not_parsed + COUNTER_SIZE;
    }
    if(capacity > SIZE_MAX - COUNTER_SIZE) {
        return NULL;
    }
    tmp = (char*)malloc(capacity);
    if(tmp == NULL) {
        return NULL;
    }
    init_count(tmp);
    if(not_parsed != 0) {
        memcpy(tmp+COUNTER_SIZE, mpac->buffer+mpac->off, not_parsed);
    }
    decr_count(mpac->buffer);

    mpac->buffer = tmp;
    mpac->used = not_parsed + COUNTER_SIZE;
    mpac->free = capacity - mpac->used;
    mpac->off = COUNTER_SIZE;
    return tmp;
}

/* When parsing paused with everything consumed and the unpacker holds the only
 * reference, the bytes before mpac->off are dead.  Drop them right away, before
 * the caller can append more, so the next read never has to move data.  A
 * buffer far past its useful size is released altogether, which keeps a large
 * buffer from being carried alongside the next record's. */
static inline bool unpacker_compact(msgpack_unpacker* mpac)
{
    if(mpac->off >= mpac->used && get_count(mpac->buffer) == 1
            && !CTX_REFERENCED(mpac)) {
        if(unpacker_capacity(mpac) > MSGPACK_UNPACKER_RECLAIM_THRESHOLD) {
            return unpacker_rebuffered(mpac, mpac->initial_buffer_size) != NULL;
        }
        mpac->free += mpac->used - COUNTER_SIZE;
        mpac->used = COUNTER_SIZE;
        mpac->off = COUNTER_SIZE;
        return true;
    }
    return false;
}

/* Before parsing resumes, release a large, mostly-consumed buffer.  Bytes
 * already parsed are dead once nothing refers to them; only the unparsed tail
 * is carried over, so this never copies a delivered payload. */
static inline void unpacker_reclaim(msgpack_unpacker* mpac)
{
    if(get_count(mpac->buffer) == 1 && !CTX_REFERENCED(mpac)
            && mpac->off > COUNTER_SIZE
            && unpacker_capacity(mpac) > MSGPACK_UNPACKER_RECLAIM_THRESHOLD
            && (mpac->off - COUNTER_SIZE) > unpacker_capacity(mpac) / 2) {
        unpacker_rebuffered(mpac, mpac->initial_buffer_size);
    }
}

bool msgpack_unpacker_init(msgpack_unpacker* mpac, size_t initial_buffer_size)
{
    char* buffer;
    void* ctx;

    if(initial_buffer_size < COUNTER_SIZE) {
        initial_buffer_size = COUNTER_SIZE;
    }

    buffer = (char*)malloc(initial_buffer_size);
    if(buffer == NULL) {
        return false;
    }

    ctx = malloc(sizeof(template_context));
    if(ctx == NULL) {
        free(buffer);
        return false;
    }

    mpac->buffer = buffer;
    mpac->used = COUNTER_SIZE;
    mpac->free = initial_buffer_size - mpac->used;
    mpac->off = COUNTER_SIZE;
    mpac->parsed = 0;
    mpac->initial_buffer_size = initial_buffer_size;
    mpac->z = NULL;
    mpac->ctx = ctx;

    init_count(mpac->buffer);

    template_init(CTX_CAST(mpac->ctx));
    CTX_CAST(mpac->ctx)->user.z = &mpac->z;
    CTX_CAST(mpac->ctx)->user.referenced = false;

    return true;
}

void msgpack_unpacker_destroy(msgpack_unpacker* mpac)
{
    msgpack_zone_free(mpac->z);
    free(mpac->ctx);
    decr_count(mpac->buffer);
}

msgpack_unpacker* msgpack_unpacker_new(size_t initial_buffer_size)
{
    msgpack_unpacker* mpac = (msgpack_unpacker*)malloc(sizeof(msgpack_unpacker));
    if(mpac == NULL) {
        return NULL;
    }

    if(!msgpack_unpacker_init(mpac, initial_buffer_size)) {
        free(mpac);
        return NULL;
    }

    return mpac;
}

void msgpack_unpacker_free(msgpack_unpacker* mpac)
{
    msgpack_unpacker_destroy(mpac);
    free(mpac);
}

/* Replaces the buffer with one of `capacity` bytes (including the counter
 * header), carrying across the unparsed tail only.  Bytes before mpac->off are
 * either dead or already handed to a zone; a buffer a result still points into
 * is pinned to its zone first.  `capacity` must be at least what the tail
 * needs; the caller has already decided the size. */
static bool unpacker_grow(msgpack_unpacker* mpac, size_t capacity)
{
    size_t tail = mpac->used - mpac->off;
    char* tmp;

    if(capacity < tail + COUNTER_SIZE) {
        capacity = tail + COUNTER_SIZE;
    }
    if(capacity > MSGPACK_UNPACKER_MAX_BUFFER_SIZE + MSGPACK_UNPACKER_PREALLOC_SLACK + COUNTER_SIZE) {
        return false;
    }

    tmp = (char*)malloc(capacity);
    if(tmp == NULL) {
        return false;
    }
    init_count(tmp);
    if(tail != 0) {
        memcpy(tmp+COUNTER_SIZE, mpac->buffer+mpac->off, tail);
    }

    // Keep the old bytes alive for any result that points into them: a zone
    // already holding the buffer keeps its reference, and the current zone is
    // given one if its in-progress objects refer to it.
    if(get_count(mpac->buffer) != 1 || CTX_REFERENCED(mpac)) {
        if(CTX_REFERENCED(mpac) && !unpacker_pin_buffer(mpac)) {
            free(tmp);
            return false;
        }
    }
    decr_count(mpac->buffer);

    mpac->buffer = tmp;
    mpac->used = tail + COUNTER_SIZE;
    mpac->off = COUNTER_SIZE;
    mpac->free = capacity - mpac->used;
    return true;
}

bool msgpack_unpacker_expand_buffer(msgpack_unpacker* mpac, size_t size)
{
    size_t pending;
    size_t tail;
    size_t need;
    size_t next_size;

    // rewind buffer
    if(mpac->used == mpac->off && get_count(mpac->buffer) == 1
            && !CTX_REFERENCED(mpac)) {
        if(unpacker_capacity(mpac) > MSGPACK_UNPACKER_RECLAIM_THRESHOLD) {
            if(unpacker_rebuffered(mpac, mpac->initial_buffer_size) == NULL) {
                return false;
            }
        } else {
            mpac->free += mpac->used - COUNTER_SIZE;
            mpac->used = COUNTER_SIZE;
            mpac->off = COUNTER_SIZE;
        }
    }

    if(mpac->free >= size) {
        return true;
    }
    if(size > MSGPACK_UNPACKER_MAX_BUFFER_SIZE) {
        // A caller cannot ask for more free space than any buffer may hold.
        return false;
    }

    pending = CTX_CAST(mpac->ctx)->pending;
    tail = mpac->used - mpac->off;
    if(size > SIZE_MAX - tail) {
        return false;
    }
    // `size` is free space wanted after the tail.  Also honour the rest of any
    // large payload the parser is waiting on, measured from mpac->off (the
    // first unparsed byte) to the end of that payload.  Take the larger of the
    // two; never add them, since payload bytes already buffered are part of
    // both.  A `pending` beyond the cap is an impossible length header and is
    // left to the caller's requests alone.
    need = tail + size;
    if(pending <= MSGPACK_UNPACKER_MAX_BUFFER_SIZE && pending != 0) {
        if(mpac->off > SIZE_MAX - pending) {
            return false;
        }
        if(mpac->off + pending > need) {
            need = mpac->off + pending;
        }
    }
    if(need > MSGPACK_UNPACKER_MAX_BUFFER_SIZE) {
        // Cannot buffer a record this large; leave it incomplete instead of
        // exhausting memory.
        return false;
    }
    // While a large payload is awaited, leave room for the caller's own request
    // past the end of that payload, so consecutive appends do not each re-grow
    // and re-copy the whole record.
    if(pending > MSGPACK_UNPACKER_PREALLOC_THRESHOLD
            && pending <= MSGPACK_UNPACKER_MAX_BUFFER_SIZE
            && size <= MSGPACK_UNPACKER_MAX_BUFFER_SIZE - pending
            && mpac->off <= MSGPACK_UNPACKER_MAX_BUFFER_SIZE - pending - size) {
        size_t past = mpac->off + pending + size;
        if(past > need) {
            need = past;
        }
    }
    // Double for ordinary appends.  A moderate wait is sized exactly to its
    // record above (once, when the header is seen), and unpacker_prealloc
    // reserves a larger one directly, so doubling there would only
    // over-allocate.  An absurd length header, which is not pre-reserved, is
    // fed by the caller's appends and must double to stay linear, with the cap
    // above bounding the peak.
    if(pending <= MSGPACK_UNPACKER_PREALLOC_THRESHOLD
            || pending > MSGPACK_UNPACKER_MAX_BUFFER_SIZE) {
        size_t based = unpacker_capacity(mpac);
        if(based <= SIZE_MAX / 2) {
            based *= 2;
            if(based > MSGPACK_UNPACKER_MAX_BUFFER_SIZE) {
                based = MSGPACK_UNPACKER_MAX_BUFFER_SIZE;
            }
            if(based > need) {
                need = based;
            }
        }
    }
    next_size = need + COUNTER_SIZE;
    return unpacker_grow(mpac, next_size);
}

/* Parsing stopped mid-record: reserve the rest of a large awaited payload now,
 * while the buffer still holds only its first bytes, so the payload is read
 * into one allocation rather than copied as the buffer fills up.  The reserve
 * includes one read's worth of slack so the appends that deliver the rest of
 * the payload do not each force another grow.  Best effort; the record stays
 * incomplete if it cannot be reserved. */
static inline void unpacker_prealloc(msgpack_unpacker* mpac)
{
    size_t pending = CTX_CAST(mpac->ctx)->pending;
    size_t slack = MSGPACK_UNPACKER_PREALLOC_SLACK;
    size_t required;

    if(pending <= MSGPACK_UNPACKER_PREALLOC_THRESHOLD
            || pending > MSGPACK_UNPACKER_MAX_BUFFER_SIZE) {
        return;
    }
    if(pending > MSGPACK_UNPACKER_MAX_BUFFER_SIZE - slack) {
        return;
    }
    if(mpac->off > MSGPACK_UNPACKER_MAX_BUFFER_SIZE - pending - slack) {
        return;
    }
    // Room for the payload and for one more read past it.
    required = mpac->off + pending + 2 * slack + COUNTER_SIZE;
    if(required <= unpacker_capacity(mpac)) {
        return;
    }
    // A record that already filled the whole cap is not going to complete; do
    // not grow for it again on every pause, or arriving bytes would be copied
    // back and forth forever.
    if(unpacker_capacity(mpac) >= MSGPACK_UNPACKER_MAX_BUFFER_SIZE + COUNTER_SIZE) {
        return;
    }
    unpacker_grow(mpac, required);
}

int msgpack_unpacker_execute(msgpack_unpacker* mpac)
{
    size_t off = mpac->off;
    int ret;

    unpacker_reclaim(mpac);

    ret = template_execute(CTX_CAST(mpac->ctx),
            mpac->buffer, mpac->used, &mpac->off);
    if(mpac->off > off) {
        mpac->parsed += mpac->off - off;
    }
    /* When parsing pauses, drop the consumed prefix before the caller can
     * append more data, and reserve the rest of a large payload while the
     * buffer is still small.  Skipped when a record finished in this call:
     * msgpack_unpacker_data still reads the buffer. */
    if(ret == 0) {
        unpacker_compact(mpac);
        unpacker_prealloc(mpac);
    }
    return ret;
}

msgpack_object msgpack_unpacker_data(msgpack_unpacker* mpac)
{
    return template_data(CTX_CAST(mpac->ctx));
}

msgpack_zone* msgpack_unpacker_release_zone(msgpack_unpacker* mpac)
{
    msgpack_zone* old = mpac->z;

    if (old == NULL) return NULL;
    if(!msgpack_unpacker_flush_zone(mpac)) {
        return NULL;
    }

    mpac->z = NULL;
    CTX_CAST(mpac->ctx)->user.z = &mpac->z;

    // The bytes this zone handed out stay in mpac->buffer.  Once it holds
    // only the unparsed tail, release it now: the tail is small, and the big
    // buffer must not linger until the next snapshot needs its own.
    if(get_count(mpac->buffer) == 1 && mpac->off > COUNTER_SIZE
            && unpacker_capacity(mpac) > MSGPACK_UNPACKER_RECLAIM_THRESHOLD) {
        unpacker_rebuffered(mpac, mpac->initial_buffer_size);
    }

    return old;
}

void msgpack_unpacker_reset_zone(msgpack_unpacker* mpac)
{
    msgpack_zone_clear(mpac->z);
}

bool msgpack_unpacker_flush_zone(msgpack_unpacker* mpac)
{
    if(CTX_REFERENCED(mpac)) {
        // Everything this zone handed out lives in mpac->buffer, which the
        // unpacker may overwrite or release once it moves on.  Pin the buffer
        // to *this* zone so those objects stay valid, and unchanged, for as
        // long as the caller holds it; the unpacker takes a fresh buffer when
        // it needs room.  A buffer already held by an earlier result gets an
        // additional reference, so dropping any one result cannot free it
        // while another still points into it.
        if(!unpacker_pin_buffer(mpac)) {
            return false;
        }
    }

    return true;
}

void msgpack_unpacker_reset(msgpack_unpacker* mpac)
{
    template_init(CTX_CAST(mpac->ctx));
    // don't reset referenced flag
    mpac->parsed = 0;
}

static inline msgpack_unpack_return unpacker_next(msgpack_unpacker* mpac,
                                                  msgpack_unpacked* result)
{
    int ret;

    msgpack_unpacked_destroy(result);

    ret = msgpack_unpacker_execute(mpac);

    if(ret < 0) {
        result->zone = NULL;
        memset(&result->data, 0, sizeof(msgpack_object));
        return (msgpack_unpack_return)ret;
    }

    if(ret == 0) {
        return MSGPACK_UNPACK_CONTINUE;
    }
    result->zone = msgpack_unpacker_release_zone(mpac);
    result->data = msgpack_unpacker_data(mpac);

    return MSGPACK_UNPACK_SUCCESS;
}

msgpack_unpack_return msgpack_unpacker_next(msgpack_unpacker* mpac,
                                            msgpack_unpacked* result)
{
    msgpack_unpack_return ret;

    ret = unpacker_next(mpac, result);
    if (ret == MSGPACK_UNPACK_SUCCESS) {
        msgpack_unpacker_reset(mpac);
    }

    return ret;
}

msgpack_unpack_return
msgpack_unpacker_next_with_size(msgpack_unpacker* mpac,
                                msgpack_unpacked* result, size_t *p_bytes)
{
    msgpack_unpack_return ret;

    ret = unpacker_next(mpac, result);
    if (ret == MSGPACK_UNPACK_SUCCESS || ret == MSGPACK_UNPACK_CONTINUE) {
        *p_bytes = mpac->parsed;
    }

    if (ret == MSGPACK_UNPACK_SUCCESS) {
        msgpack_unpacker_reset(mpac);
    }

    return ret;
}

msgpack_unpack_return
msgpack_unpack(const char* data, size_t len, size_t* off,
        msgpack_zone* result_zone, msgpack_object* result)
{
    size_t noff = 0;
    if(off != NULL) { noff = *off; }

    if(len <= noff) {
        // FIXME
        return MSGPACK_UNPACK_CONTINUE;
    }
    else {
        int e;
        template_context ctx;
        template_init(&ctx);

        ctx.user.z = &result_zone;
        ctx.user.referenced = false;

        e = template_execute(&ctx, data, len, &noff);
        if(e < 0) {
            return (msgpack_unpack_return)e;
        }

        if(off != NULL) { *off = noff; }

        if(e == 0) {
            return MSGPACK_UNPACK_CONTINUE;
        }

        *result = template_data(&ctx);

        if(noff < len) {
            return MSGPACK_UNPACK_EXTRA_BYTES;
        }

        return MSGPACK_UNPACK_SUCCESS;
    }
}

msgpack_unpack_return
msgpack_unpack_next(msgpack_unpacked* result,
        const char* data, size_t len, size_t* off)
{
    size_t noff = 0;
    msgpack_unpacked_destroy(result);

    if(off != NULL) { noff = *off; }

    if(len <= noff) {
        return MSGPACK_UNPACK_CONTINUE;
    }

    {
        int e;
        template_context ctx;
        template_init(&ctx);

        ctx.user.z = &result->zone;
        ctx.user.referenced = false;

        e = template_execute(&ctx, data, len, &noff);

        if(off != NULL) { *off = noff; }

        if(e < 0) {
            msgpack_zone_free(result->zone);
            result->zone = NULL;
            return (msgpack_unpack_return)e;
        }

        if(e == 0) {
            return MSGPACK_UNPACK_CONTINUE;
        }

        result->data = template_data(&ctx);

        return MSGPACK_UNPACK_SUCCESS;
    }
}

#if defined(MSGPACK_OLD_COMPILER_BUS_ERROR_WORKAROUND)
// FIXME: Dirty hack to avoid a bus error caused by OS X's old gcc.
static void dummy_function_to_avoid_bus_error()
{
}
#endif
