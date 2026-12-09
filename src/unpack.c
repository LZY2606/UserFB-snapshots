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


/*
 * Buffer growth tuning for the streaming unpacker.
 *
 * The unpacker keeps one contiguous working buffer that the state machine
 * parses in place and that str/bin/ext objects reference directly.  Small
 * records stay on the initial (64 KiB) staging block and are rewound at
 * record boundaries without copying.  When the parser is parked inside a
 * single large str/bin/ext value whose declared span reaches
 * MSGPACK_UNPACKER_JUMBO_MIN, the next growth jumps straight to a block
 * sized for the whole value (plus a small tail margin) instead of doubling
 * through a chain of ever-larger reallocations that each move the
 * accumulating payload.  The jump copies only the small already-buffered
 * prefix of the value (at most one read chunk in the 64 KiB socket model).
 *
 * MSGPACK_UNPACKER_BIG_COVER_MAX caps that upfront sizing: a truncated or
 * corrupt stream may carry a length header claiming hundreds of MiB or
 * ~4 GiB while no body ever arrives.  Such declarations skip the jump and
 * keep growing demand-driven from the bytes that actually arrive, so the
 * resident set stays small and the parser keeps returning CONTINUE.
 */
#ifndef MSGPACK_UNPACKER_JUMBO_MIN
#define MSGPACK_UNPACKER_JUMBO_MIN (256u * 1024u)
#endif
#ifndef MSGPACK_UNPACKER_JUMBO_HEADROOM
#define MSGPACK_UNPACKER_JUMBO_HEADROOM (64u * 1024u)
#endif
#ifndef MSGPACK_UNPACKER_BIG_COVER_MAX
#define MSGPACK_UNPACKER_BIG_COVER_MAX (32u * 1024u * 1024u)
#endif
#ifndef MSGPACK_UNPACKER_SMALL_GROWTH_MAX
#define MSGPACK_UNPACKER_SMALL_GROWTH_MAX (1u * 1024u * 1024u)
#endif

/*
 * Container (array/map) backing stores carry a hidden capacity word
 * immediately before the visible element array.  For ordinary declared
 * counts the whole store is allocated up front exactly as in the original
 * code.  A header declaring more than MSGPACK_UNPACKER_CONTAINER_PREALLOC_MAX
 * bytes of elements (e.g. a map32 claiming ~4 billion pairs in a truncated
 * stream) is not allocated in full: the store starts at
 * MSGPACK_UNPACKER_CONTAINER_LAZY_INIT elements and grows as items actually
 * arrive.  A stream whose body never shows up therefore only pays for the
 * tiny initial block.  The store lives in the result zone, so it is freed
 * with the decoded result.
 */
#ifndef MSGPACK_UNPACKER_CONTAINER_PREALLOC_MAX
#define MSGPACK_UNPACKER_CONTAINER_PREALLOC_MAX (32u * 1024u * 1024u)
#endif
#ifndef MSGPACK_UNPACKER_CONTAINER_LAZY_INIT
#define MSGPACK_UNPACKER_CONTAINER_LAZY_INIT 16u
#endif

static inline void* template_container_alloc(msgpack_zone* z,
        size_t elem_size, unsigned int n, size_t* capacity)
{
    size_t exact = (size_t)n * elem_size;
    size_t cap = n;
    size_t elems = n;

    if(exact > MSGPACK_UNPACKER_CONTAINER_PREALLOC_MAX) {
        cap = MSGPACK_UNPACKER_CONTAINER_LAZY_INIT;
        elems = cap;
    }

    /* The extra word stores `cap` just before the visible array.  Both
     * msgpack_object and msgpack_object_kv are at least pointer aligned,
     * and sizeof(size_t) is that alignment on every supported target. */
    size_t bytes = sizeof(size_t) + elems * elem_size;
    void* block = msgpack_zone_malloc(z, bytes);
    if(block == NULL) {
        return NULL;
    }
    *(size_t*)block = cap;
    if(capacity != NULL) {
        *capacity = cap;
    }
    return (char*)block + sizeof(size_t);
}

static inline int template_array_grow(unpack_user* u, msgpack_object* c)
{
    size_t used = c->via.array.size;
    msgpack_object* arr = c->via.array.ptr;
    size_t cap = *(size_t*)((char*)arr - sizeof(size_t));

    if(used < cap) {
        return 0;
    }

    size_t new_cap = cap ? cap * 2 : MSGPACK_UNPACKER_CONTAINER_LAZY_INIT;
    if(new_cap < cap) {
        new_cap = used + 1;  /* doubling wrapped */
    }

    msgpack_zone* z = *u->z;
    void* block = msgpack_zone_malloc(z,
            sizeof(size_t) + new_cap * sizeof(msgpack_object));
    if(block == NULL) {
        return MSGPACK_UNPACK_NOMEM_ERROR;
    }
    *(size_t*)block = new_cap;
    msgpack_object* new_arr = (msgpack_object*)((char*)block + sizeof(size_t));
    memcpy(new_arr, arr, used * sizeof(msgpack_object));
    c->via.array.ptr = new_arr;
    return 0;
}

static inline int template_map_grow(unpack_user* u, msgpack_object* c)
{
    size_t used = c->via.map.size;
    msgpack_object_kv* arr = c->via.map.ptr;
    size_t cap = *(size_t*)((char*)arr - sizeof(size_t));

    if(used < cap) {
        return 0;
    }

    size_t new_cap = cap ? cap * 2 : MSGPACK_UNPACKER_CONTAINER_LAZY_INIT;
    if(new_cap < cap) {
        new_cap = used + 1;  /* doubling wrapped */
    }

    msgpack_zone* z = *u->z;
    void* block = msgpack_zone_malloc(z,
            sizeof(size_t) + new_cap * sizeof(msgpack_object_kv));
    if(block == NULL) {
        return MSGPACK_UNPACK_NOMEM_ERROR;
    }
    *(size_t*)block = new_cap;
    msgpack_object_kv* new_arr =
        (msgpack_object_kv*)((char*)block + sizeof(size_t));
    memcpy(new_arr, arr, used * sizeof(msgpack_object_kv));
    c->via.map.ptr = new_arr;
    return 0;
}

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

    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }

    // Unsure whether size = 0 should be an error, and if so, what to return
    o->via.array.ptr = (msgpack_object*)template_container_alloc(
            *u->z, sizeof(msgpack_object), n, NULL);
    if(o->via.array.ptr == NULL) { return MSGPACK_UNPACK_NOMEM_ERROR; }
    return 0;
}

static inline int template_callback_array_item(unpack_user* u, msgpack_object* c, msgpack_object o)
{
    int ret = template_array_grow(u, c);
    if(ret < 0) { return ret; }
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

    if (*u->z == NULL) {
        *u->z = msgpack_zone_new(MSGPACK_ZONE_CHUNK_SIZE);
        if(*u->z == NULL) {
            return MSGPACK_UNPACK_NOMEM_ERROR;
        }
    }

    // Should size = 0 be an error? If so, what error to return?
    o->via.map.ptr = (msgpack_object_kv*)template_container_alloc(
            *u->z, sizeof(msgpack_object_kv), n, NULL);
    if(o->via.map.ptr == NULL) { return MSGPACK_UNPACK_NOMEM_ERROR; }
    return 0;
}

static inline int template_callback_map_item(unpack_user* u, msgpack_object* c, msgpack_object k, msgpack_object v)
{
    int ret = template_map_grow(u, c);
    if(ret < 0) { return ret; }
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

/*
 * Allocate a fresh block of exactly next_size, copy the unparsed suffix
 * [off, used) into it at the same COUNTER_SIZE-based layout (re-basing the
 * cursor to COUNTER_SIZE), and transfer the old block's lifetime to the
 * current result zone when decoded objects already point into its parsed
 * prefix.  Returns false (with mpac unchanged) on allocation/finalizer
 * failure.
 */
static bool unpacker_relocate(msgpack_unpacker* mpac, size_t next_size)
{
    size_t not_parsed = mpac->used - mpac->off;

    char* tmp = (char*)malloc(next_size);
    if(tmp == NULL) {
        return false;
    }

    init_count(tmp);

    memcpy(tmp + COUNTER_SIZE, mpac->buffer + mpac->off, not_parsed);

    if(CTX_REFERENCED(mpac)) {
        if(!msgpack_zone_push_finalizer(mpac->z, decr_count, mpac->buffer)) {
            free(tmp);
            return false;
        }
        CTX_REFERENCED(mpac) = false;
    } else {
        decr_count(mpac->buffer);
    }

    mpac->buffer = tmp;
    mpac->used = not_parsed + COUNTER_SIZE;
    mpac->free = next_size - mpac->used;
    mpac->off = COUNTER_SIZE;

    return true;
}

/*
 * If the parser is parked inside one large str/bin/ext value whose declared
 * span is within the upfront-sizing ceiling, make sure the active block can
 * hold the whole value from the current cursor position.  The first time this
 * is noticed (right after the length header is parsed, when only one read
 * chunk of payload has arrived), the block is relocated to a record-sized
 * one and the small arrived prefix is copied once; later calls are no-ops
 * because the block already covers the span.  Absurd declarations
 * (truncated attacks claiming hundreds of MiB / ~4 GiB) are left to
 * demand-driven growth.
 */
static void unpacker_presize_value(msgpack_unpacker* mpac)
{
    template_context* tctx = CTX_CAST(mpac->ctx);

    if(tctx->cs != MSGPACK_ACS_STR_VALUE &&
       tctx->cs != MSGPACK_ACS_BIN_VALUE &&
       tctx->cs != MSGPACK_ACS_EXT_VALUE) {
        return;
    }

    size_t span = tctx->trail;
    if(span < MSGPACK_UNPACKER_JUMBO_MIN ||
       span > MSGPACK_UNPACKER_BIG_COVER_MAX - COUNTER_SIZE
                - MSGPACK_UNPACKER_JUMBO_HEADROOM) {
        return;
    }

    size_t capacity = mpac->used + mpac->free;
    if(mpac->off > SIZE_MAX - span - MSGPACK_UNPACKER_JUMBO_HEADROOM) {
        return;  /* endpoint would wrap; fall back to demand-driven growth */
    }
    size_t needed_end = mpac->off + span + MSGPACK_UNPACKER_JUMBO_HEADROOM;
    if(capacity >= needed_end) {
        return;
    }

    /* expand_buffer(..., 0) recomputes the record cover and relocates once. */
    (void)msgpack_unpacker_expand_buffer(mpac, 0);
}

/*
 * After a complete record has been handed to the caller and the previous
 * result zone (if any) was destroyed, an oversized block left by a large
 * snapshot should not stay attached to the unpacker while the next record is
 * parsed: otherwise the next snapshot's relocation would keep the previous
 * multi-MiB generation alive through the new record's key objects and two
 * record-sized blocks would coexist.  When the parser is back at a top-level
 * header and only a small tail of already-buffered bytes remains (the chunk
 * overshoot after a record boundary in the 64 KiB read model), carry that
 * tail into a fresh small staging block and release the oversized one.  The
 * tail-size gate leaves the all-at-once feed pattern (one large buffer holding
 * many records) untouched.  Caller-held results keep their own references to
 * the old block via their zone finalizers.
 */
#ifndef MSGPACK_UNPACKER_SHRINK_MAX
#define MSGPACK_UNPACKER_SHRINK_MAX (1u * 1024u * 1024u)
#endif
#ifndef MSGPACK_UNPACKER_SHRINK_TAIL_MAX
#define MSGPACK_UNPACKER_SHRINK_TAIL_MAX (256u * 1024u)
#endif

static void unpacker_shrink_oversized(msgpack_unpacker* mpac)
{
    template_context* tctx = CTX_CAST(mpac->ctx);

    if(tctx->cs != MSGPACK_CS_HEADER) {
        return;  /* mid-record park; the active block is still in use */
    }

    size_t capacity = mpac->used + mpac->free;
    if(capacity <= MSGPACK_UNPACKER_SHRINK_MAX) {
        return;
    }

    size_t tail = mpac->used - mpac->off;
    if(tail > MSGPACK_UNPACKER_SHRINK_TAIL_MAX) {
        return;
    }

    size_t need = tail + COUNTER_SIZE;
    size_t new_size = mpac->initial_buffer_size;
    if(new_size < COUNTER_SIZE) {
        new_size = COUNTER_SIZE;
    }
    while(new_size < need) {
        size_t doubled = new_size * 2;
        if(doubled <= new_size) {
            new_size = need;
            break;
        }
        new_size = doubled;
    }

    (void)unpacker_relocate(mpac, new_size);
}

bool msgpack_unpacker_expand_buffer(msgpack_unpacker* mpac, size_t size)
{
    const size_t current_capacity = mpac->used + mpac->free;

    /*
     * Fast path: every buffered byte has already been parsed, the buffer is
     * not referenced by a live decoded result or an in-flight field, and the
     * reference counter is owned solely by the unpacker.  Rewind the parse
     * cursor to the counter prefix and reuse the block in place.  This is the
     * zero-copy common case for streams of small records that end at chunk
     * boundaries.
     */
    if(mpac->used == mpac->off && get_count(mpac->buffer) == 1
            && !CTX_REFERENCED(mpac)) {
        // rewind buffer
        mpac->free += mpac->used - COUNTER_SIZE;
        mpac->used = COUNTER_SIZE;
        mpac->off = COUNTER_SIZE;

        if(mpac->free >= size) {
            return true;
        }
    }

    /*
     * Relocate the unparsed suffix [off, used) into a fresh block and re-base
     * the parser cursor to COUNTER_SIZE, so the state machine resumes at the
     * copied suffix.  Bytes in the parsed prefix may already be referenced by
     * objects living in the current zone (map keys and earlier fields point
     * into it); unpacker_relocate hands the old block to the zone as a
     * finalizer in that case, so caller-held results keep valid, unmodified
     * pointers.
     */
    size_t not_parsed = mpac->used - mpac->off;

    if(size > SIZE_MAX - COUNTER_SIZE - not_parsed) {
        return false;
    }
    size_t need = size + not_parsed + COUNTER_SIZE;

    /*
     * Record-aware sizing: when the state machine is parked inside one large
     * str/bin/ext value, ctx->trail is the declared span of that value.  Size
     * the new block for the whole value up front so the multi-MB payload is
     * never moved by a doubling chain of reallocations.  Only the small
     * already-arrived prefix is copied here (at most one read chunk under the
     * 64 KiB socket model).  The jump is capped: a truncated stream with a
     * header claiming hundreds of MiB or ~4 GiB must not trigger a giant
     * allocation; such declarations keep demand-driven growth based on the
     * bytes that actually arrive.
     */
    template_context* tctx = CTX_CAST(mpac->ctx);
    if(tctx->cs == MSGPACK_ACS_STR_VALUE ||
       tctx->cs == MSGPACK_ACS_BIN_VALUE ||
       tctx->cs == MSGPACK_ACS_EXT_VALUE) {
        size_t span = tctx->trail;
        if(span >= MSGPACK_UNPACKER_JUMBO_MIN &&
           span <= MSGPACK_UNPACKER_BIG_COVER_MAX - COUNTER_SIZE
                    - MSGPACK_UNPACKER_JUMBO_HEADROOM) {
            size_t cover = COUNTER_SIZE + span + MSGPACK_UNPACKER_JUMBO_HEADROOM;
            if(cover > need) {
                need = cover;
            }
        }
    }

    size_t next_size;
    if(need <= MSGPACK_UNPACKER_SMALL_GROWTH_MAX) {
        /* Small growth: exponential doubling from the current capacity. */
        next_size = current_capacity >= COUNTER_SIZE
                        ? current_capacity
                        : mpac->initial_buffer_size;
        if(next_size < COUNTER_SIZE) {
            next_size = COUNTER_SIZE;
        }
        while(next_size < need) {
            size_t tmp_next_size = next_size * 2;
            if(tmp_next_size <= next_size) {
                next_size = need;
                break;
            }
            next_size = tmp_next_size;
        }
    } else {
        /*
         * Large requirement (a real snapshot or a large read): allocate the
         * needed size directly, rounded up to 16 bytes, instead of rounding to
         * a power of two which could inflate the high-water mark by up to 2x.
         */
        if(need > SIZE_MAX - 15) {
            return false;
        }
        next_size = (need + 15) & ~(size_t)15;
    }

    return unpacker_relocate(mpac, next_size);
}

int msgpack_unpacker_execute(msgpack_unpacker* mpac)
{
    size_t off = mpac->off;
    int ret = template_execute(CTX_CAST(mpac->ctx),
            mpac->buffer, mpac->used, &mpac->off);
    if(mpac->off > off) {
        mpac->parsed += mpac->off - off;
    }
    if(ret == 0) {
        /*
         * The parser is parked waiting for more bytes.  If it just learned
         * the declared span of a large value, size the buffer for that whole
         * value now rather than after several megabytes have accumulated in
         * a leftover block.  Best effort: a failed relocation leaves the
         * current block in place and demand-driven expansion still works.
         */
        unpacker_presize_value(mpac);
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

    return old;
}

void msgpack_unpacker_reset_zone(msgpack_unpacker* mpac)
{
    msgpack_zone_clear(mpac->z);
}

bool msgpack_unpacker_flush_zone(msgpack_unpacker* mpac)
{
    if(CTX_REFERENCED(mpac)) {
        if(!msgpack_zone_push_finalizer(mpac->z, decr_count, mpac->buffer)) {
            return false;
        }
        CTX_REFERENCED(mpac) = false;

        incr_count(mpac->buffer);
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

    /*
     * Release an oversized buffer left by a just-completed large record and
     * move its small unparsed tail into a fresh staging block, so the next
     * record starts against a small buffer instead of pinning the previous
     * snapshot-sized generation.  No-op for ordinary small-record streams.
     */
    unpacker_shrink_oversized(mpac);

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
