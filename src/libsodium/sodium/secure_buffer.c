
#include <stdlib.h>
#include <string.h>

#include "secure_buffer.h"
#include "utils.h"

/*
 * A managed buffer on top of a single sodium_malloc() region. The
 * control structure records everything the caller would otherwise have
 * to track by hand: the fixed capacity, the committed length, the
 * current state and the outstanding read-only borrow.
 *
 * The state machine is deliberately small:
 *
 *   writable --seal() ok--> sealed --reset()/free() ok--> writable/gone
 *      |                      |
 *      +--seal() fail--> failed <--reset()/free() lift fail--+
 *                            |
 *                       recover() ok
 *                            v
 *                         writable
 *
 * A view (borrow) can only exist in the sealed state, and every
 * transition out of sealed is refused while a view is outstanding, so
 * a borrowed pointer can never dangle because of an erase or release.
 */

#define SODIUM_SECURE_BUFFER_STATE_WRITABLE 0U
#define SODIUM_SECURE_BUFFER_STATE_SEALED   1U
#define SODIUM_SECURE_BUFFER_STATE_FAILED   2U

struct sodium_secure_buffer {
    unsigned char            *region;
    size_t                    capacity;
    size_t                    length;
    unsigned int              state;
    unsigned int              borrowed;
    sodium_secure_buffer_ops  ops;
};

static int
_sodium_secure_buffer_default_protect_readonly(void *ptr, size_t size)
{
    (void) size;
    return sodium_mprotect_readonly(ptr);
}

static int
_sodium_secure_buffer_default_protect_readwrite(void *ptr, size_t size)
{
    (void) size;
    return sodium_mprotect_readwrite(ptr);
}

static void
_sodium_secure_buffer_default_zero(void *ptr, size_t size)
{
    sodium_memzero(ptr, size);
}

static void
_sodium_secure_buffer_default_release(void *ptr)
{
    sodium_free(ptr);
}

int
sodium_secure_buffer_page_protection_available(void)
{
    return _sodium_page_protection_available();
}

static sodium_secure_buffer *
_sodium_secure_buffer_alloc(size_t capacity, const sodium_secure_buffer_ops *ops)
{
    sodium_secure_buffer *buf;
    sodium_secure_buffer_ops default_ops = {
        _sodium_secure_buffer_default_protect_readonly,
        _sodium_secure_buffer_default_protect_readwrite,
        _sodium_secure_buffer_default_zero,
        _sodium_secure_buffer_default_release
    };

    if (ops != NULL &&
        (ops->protect_readonly == NULL || ops->protect_readwrite == NULL ||
         ops->zero == NULL || ops->release == NULL)) {
        return NULL;
    }
    if ((buf = (sodium_secure_buffer *) calloc(1U, sizeof *buf)) == NULL) {
        return NULL;
    }
    /* sodium_malloc(0) still reserves a guarded region. */
    if ((buf->region = (unsigned char *) sodium_malloc(capacity)) == NULL) {
        free(buf);
        return NULL;
    }
    buf->capacity = capacity;
    buf->length   = 0U;
    buf->state    = SODIUM_SECURE_BUFFER_STATE_WRITABLE;
    buf->borrowed = 0U;
    buf->ops      = ops == NULL ? default_ops : *ops;

    return buf;
}

sodium_secure_buffer *
sodium_secure_buffer_alloc(size_t capacity)
{
    return _sodium_secure_buffer_alloc(capacity, NULL);
}

sodium_secure_buffer *
sodium_secure_buffer_alloc_with_ops(size_t                          capacity,
                                    const sodium_secure_buffer_ops *ops)
{
    return _sodium_secure_buffer_alloc(capacity, ops);
}

static void
_sodium_secure_buffer_enter_failed(sodium_secure_buffer *buf)
{
    /* Any view handed out before the failed transition is now invalid. */
    buf->borrowed = 0U;
    buf->state    = SODIUM_SECURE_BUFFER_STATE_FAILED;
}

int
sodium_secure_buffer_append(sodium_secure_buffer *buf,
                            const unsigned char *data, size_t len)
{
    if (buf == NULL || (data == NULL && len > 0U)) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->state != SODIUM_SECURE_BUFFER_STATE_WRITABLE) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    /* Capacity check first: a rejected append never grows the region. */
    if (len > buf->capacity - buf->length) {
        return SODIUM_SECURE_BUFFER_ERROR_WOULD_EXCEED;
    }
    if (len > 0U) {
        memcpy(buf->region + buf->length, data, len);
        buf->length += len;
    }
    return 0;
}

int
sodium_secure_buffer_seal(sodium_secure_buffer *buf)
{
    if (buf == NULL) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->state != SODIUM_SECURE_BUFFER_STATE_WRITABLE) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    /*
     * Without page-level protection a read-only seal cannot be enforced
     * physically, so it must never be announced as a successful seal.
     * The buffer stays writable and fully releasable.
     */
    if (sodium_secure_buffer_page_protection_available() == 0) {
        return SODIUM_SECURE_BUFFER_ERROR_PROTECT;
    }
    if (buf->ops.protect_readonly(buf->region, buf->capacity) != 0) {
        _sodium_secure_buffer_enter_failed(buf);
        return SODIUM_SECURE_BUFFER_ERROR_PROTECT;
    }
    buf->state = SODIUM_SECURE_BUFFER_STATE_SEALED;

    return 0;
}

const unsigned char *
sodium_secure_buffer_view(sodium_secure_buffer *buf, size_t *len)
{
    if (buf == NULL || buf->state != SODIUM_SECURE_BUFFER_STATE_SEALED) {
        return NULL;
    }
    buf->borrowed = 1U;
    if (len != NULL) {
        *len = buf->length;
    }
    return buf->region;
}

int
sodium_secure_buffer_return_view(sodium_secure_buffer *buf)
{
    if (buf == NULL || buf->state != SODIUM_SECURE_BUFFER_STATE_SEALED ||
        buf->borrowed == 0U) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    buf->borrowed = 0U;

    return 0;
}

int
sodium_secure_buffer_reset(sodium_secure_buffer *buf)
{
    if (buf == NULL) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->state == SODIUM_SECURE_BUFFER_STATE_FAILED) {
        /* Recover explicitly before anything can be erased. */
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->borrowed != 0U) {
        return SODIUM_SECURE_BUFFER_ERROR_BORROWED;
    }
    if (buf->state == SODIUM_SECURE_BUFFER_STATE_SEALED) {
        /* Confirm read-only protection is lifted before erasing. */
        if (buf->ops.protect_readwrite(buf->region, buf->capacity) != 0) {
            _sodium_secure_buffer_enter_failed(buf);
            return SODIUM_SECURE_BUFFER_ERROR_PROTECT;
        }
        buf->state = SODIUM_SECURE_BUFFER_STATE_WRITABLE;
    }
    /* Erase the whole usable region, not just the committed prefix. */
    buf->ops.zero(buf->region, buf->capacity);
    buf->length = 0U;

    return 0;
}

int
sodium_secure_buffer_recover(sodium_secure_buffer *buf)
{
    if (buf == NULL || buf->state != SODIUM_SECURE_BUFFER_STATE_FAILED) {
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->ops.protect_readwrite(buf->region, buf->capacity) != 0) {
        return SODIUM_SECURE_BUFFER_ERROR_PROTECT;
    }
    buf->borrowed = 0U;
    buf->state    = SODIUM_SECURE_BUFFER_STATE_WRITABLE;

    return 0;
}

int
sodium_secure_buffer_free(sodium_secure_buffer *buf)
{
    if (buf == NULL) {
        return 0;
    }
    if (buf->state == SODIUM_SECURE_BUFFER_STATE_FAILED) {
        /* The caller still owns the object; recover before releasing. */
        return SODIUM_SECURE_BUFFER_ERROR_STATE;
    }
    if (buf->borrowed != 0U) {
        return SODIUM_SECURE_BUFFER_ERROR_BORROWED;
    }
    if (buf->state == SODIUM_SECURE_BUFFER_STATE_SEALED) {
        /*
         * The protection lift has to succeed first. On failure nothing
         * is erased or released and cleanup is not claimed: the object
         * stays owned by the caller in the failed state.
         */
        if (buf->ops.protect_readwrite(buf->region, buf->capacity) != 0) {
            _sodium_secure_buffer_enter_failed(buf);
            return SODIUM_SECURE_BUFFER_ERROR_PROTECT;
        }
        buf->state = SODIUM_SECURE_BUFFER_STATE_WRITABLE;
    }
    buf->ops.zero(buf->region, buf->capacity);
    buf->ops.release(buf->region);
    buf->region = NULL;
    free(buf);

    return 0;
}

size_t
sodium_secure_buffer_capacity(const sodium_secure_buffer *buf)
{
    return buf == NULL ? 0U : buf->capacity;
}

size_t
sodium_secure_buffer_length(const sodium_secure_buffer *buf)
{
    return buf == NULL ? 0U : buf->length;
}

int
sodium_secure_buffer_is_sealed(const sodium_secure_buffer *buf)
{
    return buf != NULL && buf->state == SODIUM_SECURE_BUFFER_STATE_SEALED;
}
