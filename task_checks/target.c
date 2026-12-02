/* Full-consumption checks for length-delimited callback fields.
 *
 * Hand-written nanopb descriptors, no protoc required. The messages are:
 *
 *   message Inner {
 *     optional bytes data = 1;   // callback field
 *   }
 *   message Outer {
 *     optional bytes data  = 1; // callback field, strict candidate
 *     repeated int32 packed = 2; // callback field, packed candidate
 *     optional Inner inner = 3;
 *     optional int32 next  = 4;  // plain field following the callbacks
 *   }
 *
 * Messages are produced with the ordinary pb_encode writer and decoded with
 * pb_decode_with_policy(). Groups: normal, boundary, compatibility.
 */

#include <string.h>
#include <stdint.h>
#include "pb_decode.h"
#include "pb_encode.h"
#include "task_review/check.h"

/* ---- Message structures and descriptors --------------------------------- */

typedef struct _Inner {
    pb_callback_t data;
} Inner;

#define Inner_FIELDLIST(X, a) \
X(a, CALLBACK, OPTIONAL, BYTES, data, 1)
#define Inner_CALLBACK pb_default_field_callback
#define Inner_DEFAULT NULL
extern const pb_msgdesc_t Inner_msg;
PB_BIND(Inner, Inner, 2)

typedef struct _Outer {
    pb_callback_t data;
    pb_callback_t packed;
    bool has_inner;
    Inner inner;
    bool has_next;
    int32_t next;
} Outer;

#define Outer_FIELDLIST(X, a) \
X(a, CALLBACK, OPTIONAL, BYTES,   data,   1) \
X(a, CALLBACK, REPEATED, INT32,   packed, 2) \
X(a, STATIC,   OPTIONAL, MESSAGE, inner,  3) \
X(a, STATIC,   OPTIONAL, INT32,   next,   4)
#define Outer_CALLBACK pb_default_field_callback
#define Outer_DEFAULT NULL
#define Outer_inner_MSGTYPE Inner
extern const pb_msgdesc_t Outer_msg;
PB_BIND(Outer, Outer, 2)

/* ---- Decode policy ------------------------------------------------------- */

typedef struct {
    uint32_t strict_tag;       /* Field required to consume its substream */
    uint32_t ignore_tag;       /* Field explicitly allowed to ignore tail */
    uint32_t last_strict_tag;  /* Last field seen by the strict hook */
    uint32_t last_ignore_tag;  /* Last field seen by the ignore hook */
} policy_arg_t;

static bool strict_hook(const pb_field_iter_t *field, void *arg)
{
    policy_arg_t *p = (policy_arg_t*)arg;
    p->last_strict_tag = field->tag;
    return field->tag == p->strict_tag;
}

static bool ignore_hook(const pb_field_iter_t *field, void *arg)
{
    policy_arg_t *p = (policy_arg_t*)arg;
    p->last_ignore_tag = field->tag;
    return field->tag == p->ignore_tag;
}

static pb_callback_consume_t policy_with(policy_arg_t *p)
{
    pb_callback_consume_t c;
    c.strict = strict_hook;
    c.allow_ignore = ignore_hook;
    c.arg = p;
    return c;
}

/* ---- Application field callback with selectable behavior ---------------- */

enum cb_mode {
    CB_FULL,       /* Read the whole substream, one byte per loop */
    CB_ONE_BYTE,   /* Read exactly one byte per invocation */
    CB_NONE,       /* Return success without reading anything */
    CB_FAIL,       /* Report an application failure */
    CB_IGNORE      /* Read one byte, then request an explicit ignore */
};

typedef struct {
    enum cb_mode mode;
    unsigned calls;
    pb_byte_t last_byte;
    bool ignore_requested;
    bool ignore_granted;
} cb_arg_t;

static bool field_callback(pb_istream_t *stream, const pb_field_t *field, void **arg)
{
    cb_arg_t *a = *(cb_arg_t**)arg;
    PB_UNUSED(field);
    a->calls++;

    switch (a->mode)
    {
        case CB_FULL:
            while (stream->bytes_left)
            {
                pb_byte_t b;
                if (!pb_read(stream, &b, 1))
                    return false;
                a->last_byte = b;
            }
            return true;

        case CB_ONE_BYTE:
            if (stream->bytes_left)
            {
                if (!pb_read(stream, &a->last_byte, 1))
                    return false;
            }
            return true;

        case CB_NONE:
            return true;

        case CB_FAIL:
#ifndef PB_NO_ERRMSG
            stream->errmsg = "app callback failed";
#endif
            return false;
        case CB_IGNORE:
            /* Read a single byte on the first invocation; afterwards rely on
             * the explicitly granted ignore instead of consuming more. */
            if (a->calls == 1 && stream->bytes_left)
            {
                if (!pb_read(stream, &a->last_byte, 1))
                    return false;
            }
            a->ignore_requested = true;
            a->ignore_granted = pb_ignore_callback_remainder(stream);
            return true;
    }
    return false;
}

static void bind_callback(pb_callback_t *slot, cb_arg_t *arg)
{
    slot->funcs.decode = &field_callback;
    slot->arg = arg;
}

/* Error message checks are meaningful only when errmsg support is built in. */
#ifdef PB_NO_ERRMSG
#define TASK_CHECK_ERRMSG(stream, expected) TASK_CHECK(PB_GET_ERROR(stream) != NULL)
#else
#define TASK_CHECK_ERRMSG(stream, expected) \
    TASK_CHECK(strcmp(PB_GET_ERROR(stream), (expected)) == 0)
#endif

/* ---- Custom input stream that can short read ----------------------------- */

typedef struct {
    const pb_byte_t *data;
    size_t size;
    size_t position;
    size_t fail_after;  /* Bytes available before the stream short reads */
} custom_state_t;

static bool custom_read(pb_istream_t *stream, pb_byte_t *buf, size_t count)
{
    custom_state_t *st = (custom_state_t*)stream->state;

    if (st->position + count > st->size ||
        st->position + count > st->fail_after)
    {
#ifndef PB_NO_ERRMSG
        stream->errmsg = "simulated short read";
#endif
        stream->bytes_left = 0;
        return false;
    }

    if (buf != NULL)
        memcpy(buf, st->data + st->position, count);
    st->position += count;
    return true;
}

static pb_istream_t custom_stream(custom_state_t *st, const pb_byte_t *data,
                                  size_t size, size_t fail_after)
{
    pb_istream_t stream;
    st->data = data;
    st->size = size;
    st->position = 0;
    st->fail_after = fail_after;
    stream.callback = &custom_read;
    stream.state = st;
    stream.bytes_left = size;
#ifndef PB_NO_ERRMSG
    stream.errmsg = NULL;
#endif
    return stream;
}

/* ---- Plain writers ------------------------------------------------------- */

static const pb_byte_t payload4[] = {0x10, 0x20, 0x30, 0x40};

/* field 1 (length-delimited) followed by the plain field 4 varint */
static size_t write_data_then_next(pb_byte_t *buf, size_t cap,
                                   const pb_byte_t *pl, size_t plen, int32_t nxt)
{
    pb_ostream_t out = pb_ostream_from_buffer(buf, cap);
    if (!pb_encode_tag(&out, PB_WT_STRING, 1)) return 0;
    if (!pb_encode_string(&out, pl, plen)) return 0;
    if (!pb_encode_tag(&out, PB_WT_VARINT, 4)) return 0;
    if (!pb_encode_varint(&out, (uint64_t)nxt)) return 0;
    return out.bytes_written;
}

/* packed field 2 holding three single-byte varints */
static size_t write_packed(pb_byte_t *buf, size_t cap)
{
    static const pb_byte_t values[] = {1, 2, 3};
    pb_ostream_t out = pb_ostream_from_buffer(buf, cap);
    if (!pb_encode_tag(&out, PB_WT_STRING, 2)) return 0;
    if (!pb_encode_string(&out, values, sizeof values)) return 0;
    return out.bytes_written;
}

/* field 2 present as an unpacked scalar varint */
static size_t write_unpacked_scalar(pb_byte_t *buf, size_t cap, uint32_t value)
{
    pb_ostream_t out = pb_ostream_from_buffer(buf, cap);
    if (!pb_encode_tag(&out, PB_WT_VARINT, 2)) return 0;
    if (!pb_encode_varint(&out, value)) return 0;
    return out.bytes_written;
}

/* outer field 3 wrapping an Inner with a field 1 byte payload */
static size_t write_nested(pb_byte_t *buf, size_t cap,
                           const pb_byte_t *pl, size_t plen, int32_t nxt)
{
    pb_byte_t inner_buf[32];
    pb_ostream_t inner = pb_ostream_from_buffer(inner_buf, sizeof inner_buf);
    pb_ostream_t out = pb_ostream_from_buffer(buf, cap);
    if (!pb_encode_tag(&inner, PB_WT_STRING, 1)) return 0;
    if (!pb_encode_string(&inner, pl, plen)) return 0;
    if (!pb_encode_tag(&out, PB_WT_STRING, 3)) return 0;
    if (!pb_encode_string(&out, inner_buf, inner.bytes_written)) return 0;
    if (!pb_encode_tag(&out, PB_WT_VARINT, 4)) return 0;
    if (!pb_encode_varint(&out, (uint64_t)nxt)) return 0;
    return out.bytes_written;
}

/* ============================ normal cases =============================== */

static int normal_full_consumption(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 7);
    Outer msg = {0};
    cb_arg_t cb = {CB_FULL, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    {
        pb_decode_ctx_t ctx = {&consume};
        TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    }

    TASK_CHECK(cb.calls == 1);
    TASK_CHECK(cb.last_byte == 0x40);
    TASK_CHECK(parg.last_strict_tag == 1);
    TASK_CHECK(msg.has_next && msg.next == 7); /* parent realigned, next field read */
    TASK_CHECK(stream.bytes_left == 0);
    return 0;
}

static int normal_packed_multiple_callbacks(void)
{
    pb_byte_t buf[64];
    size_t len = write_packed(buf, sizeof buf);
    Outer msg = {0};
    cb_arg_t cb = {CB_ONE_BYTE, 0, 0, false, false};
    policy_arg_t parg = {2, 0, 0, 0}; /* packed field 2 is strict */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.packed, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* Repeated packed values allow several callbacks as long as each made
     * progress. */
    TASK_CHECK(cb.calls == 3);
    TASK_CHECK(cb.last_byte == 3);
    TASK_CHECK(stream.bytes_left == 0);
    return 0;
}

static int normal_following_plain_field(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 11);
    Outer msg = {0};
    cb_arg_t cb = {CB_FULL, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK(msg.has_next && msg.next == 11);
    return 0;
}

/* =========================== boundary cases ============================== */

static int boundary_no_progress_single_value(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 5);
    Outer msg = {0};
    cb_arg_t cb = {CB_NONE, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;
    pb_byte_t probe = 0;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* The strict result identifies field 1 and the no-progress condition. */
    TASK_CHECK(parg.last_strict_tag == 1);
    TASK_CHECK_ERRMSG(&stream, "callback did not consume field");
    /* Parent stream is marked unreadable; the tail was not parsed as field 4. */
    TASK_CHECK(!pb_read(&stream, &probe, 1));
    TASK_CHECK(!msg.has_next);
    return 0;
}

static int boundary_application_callback_failure(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 5);
    Outer msg = {0};
    cb_arg_t cb = {CB_FAIL, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;
    pb_byte_t probe = 0;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* Original application error survives the cleanup path. */
    TASK_CHECK_ERRMSG(&stream, "app callback failed");
    TASK_CHECK(cb.calls == 1);
    /* Decode cannot continue; remaining bytes are not treated as later fields. */
    TASK_CHECK(!pb_read(&stream, &probe, 1));
    TASK_CHECK(!msg.has_next);
    return 0;
}

static int boundary_short_read_custom_stream(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 5);
    Outer msg = {0};
    cb_arg_t cb = {CB_FULL, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    custom_state_t cst;
    pb_istream_t stream;
    pb_decode_ctx_t ctx;
    pb_byte_t probe = 0;

    bind_callback(&msg.data, &cb);
    /* Tag, length and two payload bytes are available, then the source ends. */
    stream = custom_stream(&cst, buf, len, 4);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* First error is the input short read, not a cleanup-generated message. */
    TASK_CHECK_ERRMSG(&stream, "simulated short read");
    TASK_CHECK(!pb_read(&stream, &probe, 1));
    TASK_CHECK(!msg.has_next);
    return 0;
}

static int boundary_short_read_memory_stream(void)
{
    /* Field 1 advertises 5 bytes but only two payload bytes follow. */
    static const pb_byte_t truncated[] = {0x0A, 0x05, 0x01, 0x02};
    Outer msg = {0};
    cb_arg_t cb = {CB_FULL, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(truncated, sizeof truncated);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK_ERRMSG(&stream, "parent stream too short");
    TASK_CHECK(cb.calls == 0);
    return 0;
}

static int boundary_explicit_ignore_allowed(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 9);
    Outer msg = {0};
    cb_arg_t cb = {CB_IGNORE, 0, 0, false, false};
    policy_arg_t parg = {1, 1, 0, 0}; /* strict field 1, ignore granted to 1 */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    TASK_CHECK(cb.ignore_requested && cb.ignore_granted);
    TASK_CHECK(parg.last_ignore_tag == 1);
    /* Successful explicit ignore realigns the parent stream and continues. */
    TASK_CHECK(msg.has_next && msg.next == 9);
    TASK_CHECK(stream.bytes_left == 0);
    return 0;
}

static int boundary_ignore_without_grant_rejected(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 9);
    Outer msg = {0};
    cb_arg_t cb = {CB_IGNORE, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0}; /* strict field 1, no ignore grant */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* The application cannot establish the ignore evidence by itself. */
    TASK_CHECK(cb.ignore_requested && !cb.ignore_granted);
    TASK_CHECK_ERRMSG(&stream, "callback did not consume field");
    TASK_CHECK(!msg.has_next);
    return 0;
}

/* ========================= compatibility cases ========================== */

static int compat_legacy_plain_decode(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 3);
    Outer msg = {0};
    cb_arg_t cb = {CB_NONE, 0, 0, false, false};
    pb_istream_t stream;

    /* No policy at all: old behavior, auto-drain keeps the decode working. */
    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    TASK_CHECK(pb_decode(&stream, &Outer_msg, &msg));
    TASK_CHECK(cb.calls == 1);
    TASK_CHECK(msg.has_next && msg.next == 3);
    TASK_CHECK(stream.bytes_left == 0);
    return 0;
}

static int compat_legacy_nonstrict_policy(void)
{
    pb_byte_t buf[64];
    size_t len = write_data_then_next(buf, sizeof buf, payload4, sizeof payload4, 4);
    Outer msg = {0};
    cb_arg_t cb = {CB_NONE, 0, 0, false, false};
    policy_arg_t parg = {0, 0, 0, 0}; /* strict() never returns true */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.data, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK(msg.has_next && msg.next == 4);
    return 0;
}

static int compat_legacy_packed_loop(void)
{
    pb_byte_t buf[64];
    size_t len = write_packed(buf, sizeof buf);
    Outer msg = {0};
    cb_arg_t cb = {CB_ONE_BYTE, 0, 0, false, false};
    policy_arg_t parg = {0, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.packed, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK(cb.calls == 3);
    return 0;
}

static int compat_unpacked_scalar_unchanged(void)
{
    pb_byte_t buf[16];
    size_t len = write_unpacked_scalar(buf, sizeof buf, 5);
    Outer msg = {0};
    cb_arg_t cb = {CB_ONE_BYTE, 0, 0, false, false};
    policy_arg_t parg = {2, 0, 0, 0};
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    /* Scalar (non length-delimited) callbacks take the stack-substream path
     * and are not subject to substream consumption enforcement. */
    bind_callback(&msg.packed, &cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK(cb.calls == 1 && cb.last_byte == 5);
    return 0;
}

static int compat_nested_scope_granted(void)
{
    pb_byte_t buf[64];
    size_t len = write_nested(buf, sizeof buf, payload4, sizeof payload4, 6);
    Outer msg = {0};
    cb_arg_t inner_cb = {CB_IGNORE, 0, 0, false, false};
    policy_arg_t parg = {1, 1, 0, 0}; /* Inner.data tag 1 strict and ignorable */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;

    bind_callback(&msg.inner.data, &inner_cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));
    TASK_CHECK(inner_cb.ignore_granted);
    TASK_CHECK(msg.has_next && msg.next == 6);
    return 0;
}

static int compat_nested_scope_cannot_self_grant(void)
{
    pb_byte_t buf[64];
    size_t len = write_nested(buf, sizeof buf, payload4, sizeof payload4, 6);
    Outer msg = {0};
    cb_arg_t inner_cb = {CB_IGNORE, 0, 0, false, false};
    policy_arg_t parg = {1, 0, 0, 0}; /* strict, but no ignore grant anywhere */
    pb_callback_consume_t consume = policy_with(&parg);
    pb_istream_t stream;
    pb_decode_ctx_t ctx;
    pb_byte_t probe = 0;

    bind_callback(&msg.inner.data, &inner_cb);
    stream = pb_istream_from_buffer(buf, len);
    ctx.consume = &consume;
    TASK_CHECK(!pb_decode_with_policy(&stream, &Outer_msg, &msg, 0, &ctx));

    /* A nested callback cannot manufacture ignore evidence for its field. */
    TASK_CHECK(inner_cb.ignore_requested && !inner_cb.ignore_granted);
    TASK_CHECK_ERRMSG(&stream, "callback did not consume field");
    TASK_CHECK(!msg.has_next);
    /* The unreadable condition propagates to the parent stream: the outer
     * tail must not become a readable sequence of later fields. */
    TASK_CHECK(!pb_read(&stream, &probe, 1));
    return 0;
}

const struct task_case task_cases[] = {
    {"normal",        "full_consumption",             normal_full_consumption},
    {"normal",        "packed_multiple_callbacks",    normal_packed_multiple_callbacks},
    {"normal",        "following_plain_field",        normal_following_plain_field},

    {"boundary",      "no_progress_single_value",     boundary_no_progress_single_value},
    {"boundary",      "application_callback_failure", boundary_application_callback_failure},
    {"boundary",      "short_read_custom_stream",     boundary_short_read_custom_stream},
    {"boundary",      "short_read_memory_stream",     boundary_short_read_memory_stream},
    {"boundary",      "explicit_ignore_allowed",      boundary_explicit_ignore_allowed},
    {"boundary",      "ignore_without_grant",         boundary_ignore_without_grant_rejected},

    {"compatibility", "legacy_plain_decode",          compat_legacy_plain_decode},
    {"compatibility", "legacy_nonstrict_policy",      compat_legacy_nonstrict_policy},
    {"compatibility", "legacy_packed_loop",           compat_legacy_packed_loop},
    {"compatibility", "unpacked_scalar_unchanged",    compat_unpacked_scalar_unchanged},
    {"compatibility", "nested_scope_granted",         compat_nested_scope_granted},
    {"compatibility", "nested_scope_cannot_self_grant", compat_nested_scope_cannot_self_grant},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
