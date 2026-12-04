/*
 * DUMA - Red-Zone memory allocator.
 * Internal adapter interface for the offline access diagnostics.
 *
 * The real allocator adapter (duma.c) calls these helpers while it already
 * holds the allocator lock and knows the true red-zone layout.  The
 * interpreter in duma_access.c never looks at the slot table or allocList.
 */

#ifndef DUMA_ACCESS_INTERNAL_H
#define DUMA_ACCESS_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include "duma.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enable tracking at the end of duma_init(). */
void _duma_access_enable(void);

/*
 * Transaction lock for allocator operations that must be observed atomically
 * (free and realloc).  These are recursive so nested notifications are fine.
 */
void _duma_access_txn_begin(void);
void _duma_access_txn_end(void);

/*
 * Register a positive-length live user allocation.  Returns the new identity,
 * or 0 when diagnostics are unavailable (which latches the module off without
 * disturbing the allocator).  The ranges are the real layout:
 *   map_start/map_size   the complete internal mapping
 *   guard_start/guard_size the inaccessible red-zone page(s)
 *   slack_before/after   readable alignment bytes outside the request
 * Any of the slack or guard sizes may be zero.
 */
duma_alloc_identity _duma_access_note_alloc(uintptr_t request_start,
                                            size_t request_size,
                                            unsigned source,
                                            uintptr_t map_start,
                                            size_t map_size,
                                            uintptr_t guard_start,
                                            size_t guard_size,
                                            uintptr_t slack_before_start,
                                            size_t slack_before_size,
                                            uintptr_t slack_after_start,
                                            size_t slack_after_size);

/* The block was freed; retained_map != 0 means the mapping still exists. */
void _duma_access_note_free(duma_alloc_identity identity, int retained_map);

/* Mark an old identity as ended by a successful realloc. Call before the
 * matching free notification so the lifecycle state stays REALLOCATED. */
void _duma_access_note_reallocated(duma_alloc_identity identity);

/* First stage of freed-mapping withdrawal: the mapping shrank to map_size. */
void _duma_access_note_shrink(duma_alloc_identity identity,
                              uintptr_t map_start,
                              size_t map_size);

/* Second stage: the mapping is gone. */
void _duma_access_note_unmapped(duma_alloc_identity identity);

/* Forget the identity stored in a slot that was reset to empty. */
void _duma_access_note_slot_cleared(duma_alloc_identity identity);

#ifdef __cplusplus
}
#endif

#endif /* DUMA_ACCESS_INTERNAL_H */
