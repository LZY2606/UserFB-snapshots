
#ifndef sodium_secure_buffer_H
#define sodium_secure_buffer_H

#include <stddef.h>

#include "export.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Managed, fixed-capacity buffer backed by sodium_malloc().
 *
 * A sodium_secure_buffer owns a single guarded region of a fixed
 * capacity and keeps track of its own state, so callers never have to
 * remember the current length or protection mode themselves.
 *
 * The buffer moves through three explicit states:
 *
 * - writable: the caller may append data; no read-only view exists.
 * - sealed:   the whole region has been switched to read-only by page
 *             protection. Only a sealed buffer hands out a logical
 *             read-only view (a borrow) of the committed content.
 * - failed:   a protection transition did not complete. The object
 *             stays valid and remains owned by the caller, appends are
 *             disabled, any previous view is invalidated, and the
 *             caller can use sodium_secure_buffer_recover() to retry
 *             the transition back into the writable (erasable) state.
 *
 * Reset and destruction make the ownership rules explicit: an
 * outstanding read-only borrow is rejected, read-only protection is
 * confirmed to be lifted before anything is erased, and a failed
 * protection lift is never followed by an erase, a release or a
 * successful cleanup claim.
 *
 * On platforms without page protection, sealing can never succeed:
 * sodium_secure_buffer_page_protection_available() reports 0, seal
 * operations return SODIUM_SECURE_BUFFER_ERROR_PROTECT without claiming
 * physical sealing, and the buffer stays writable and releasable. The
 * underlying sodium_malloc()/sodium_free() allocation is otherwise
 * unchanged.
 */

typedef struct sodium_secure_buffer sodium_secure_buffer;

/*
 * Protection and erasure operations used by a buffer. Passing a NULL
 * ops pointer to sodium_secure_buffer_alloc_with_ops() selects the
 * built-in implementations, which call sodium_mprotect_readonly(),
 * sodium_mprotect_readwrite(), sodium_memzero() and sodium_free() on
 * the backing sodium_malloc() region.
 *
 * Custom ops receive the region's user pointer and its full capacity.
 * They are intended for platforms with their own protection primitives
 * and for deterministic testing; the ops structure is copied at
 * allocation time.
 */
typedef struct sodium_secure_buffer_ops {
    int  (*protect_readonly)(void *ptr, size_t size);
    int  (*protect_readwrite)(void *ptr, size_t size);
    void (*zero)(void *ptr, size_t size);
    void (*release)(void *ptr);
} sodium_secure_buffer_ops;

/* Operation was not allowed in the current state (or bad argument). */
#define SODIUM_SECURE_BUFFER_ERROR_STATE (-1)

/* The append would exceed the fixed capacity. */
#define SODIUM_SECURE_BUFFER_ERROR_WOULD_EXCEED (-2)

/* A read-only view has not been returned yet. */
#define SODIUM_SECURE_BUFFER_ERROR_BORROWED (-3)

/* A page protection transition failed; the buffer is in failed state. */
#define SODIUM_SECURE_BUFFER_ERROR_PROTECT (-4)

SODIUM_EXPORT
sodium_secure_buffer *sodium_secure_buffer_alloc(size_t capacity)
    __attribute__((malloc));

SODIUM_EXPORT
sodium_secure_buffer *sodium_secure_buffer_alloc_with_ops(
    size_t capacity, const sodium_secure_buffer_ops *ops)
    __attribute__((malloc));

/*
 * Refuses (returns an error) while a view is borrowed or while the
 * buffer is in failed state. On success the buffer is erased and
 * released; on refusal the object stays valid and owned by the caller.
 */
SODIUM_EXPORT
int sodium_secure_buffer_free(sodium_secure_buffer *buf);

/*
 * Appends data to the committed region while the buffer is writable.
 * The capacity is checked first: an append that would overflow is
 * rejected and never grows the valid region. A zero-length append is
 * always accepted while writable.
 */
SODIUM_EXPORT
int sodium_secure_buffer_append(sodium_secure_buffer *buf,
                                const unsigned char *data, size_t len);

/*
 * Seals the buffer: the whole region is switched to read-only. A view
 * can only be borrowed after this actually succeeds. On protection
 * failure the buffer enters the failed state.
 */
SODIUM_EXPORT
int sodium_secure_buffer_seal(sodium_secure_buffer *buf);

/*
 * Returns a logical read-only view of the committed content, or NULL if
 * the buffer is not sealed. The borrow stays outstanding until
 * sodium_secure_buffer_return_view() is called. If len is not NULL it is
 * set to the committed length.
 */
SODIUM_EXPORT
const unsigned char *sodium_secure_buffer_view(sodium_secure_buffer *buf,
                                               size_t *len);

/* Returns the outstanding view. Only valid while sealed. */
SODIUM_EXPORT
int sodium_secure_buffer_return_view(sodium_secure_buffer *buf);

/*
 * Lifts read-only protection (if any), erases the whole usable region
 * and returns the buffer to an empty writable state. Borrowed views are
 * rejected. A failed protection lift puts the buffer in failed state
 * without erasing anything.
 */
SODIUM_EXPORT
int sodium_secure_buffer_reset(sodium_secure_buffer *buf);

/*
 * Retries the transition out of a failed protection transition so the
 * buffer becomes writable (and erasable) again. Nothing is erased by
 * this call. Returns an error unless the buffer was in failed state.
 */
SODIUM_EXPORT
int sodium_secure_buffer_recover(sodium_secure_buffer *buf);

SODIUM_EXPORT
size_t sodium_secure_buffer_capacity(const sodium_secure_buffer *buf);

SODIUM_EXPORT
size_t sodium_secure_buffer_length(const sodium_secure_buffer *buf);

SODIUM_EXPORT
int sodium_secure_buffer_is_sealed(const sodium_secure_buffer *buf);

/* 1 when successful sealing provides physical, page-level protection. */
SODIUM_EXPORT
int sodium_secure_buffer_page_protection_available(void);

#ifdef __cplusplus
}
#endif

#endif
