/* -*- C -*- */

/**
 * @file guard_api.h
 * @brief Optional guard-page attribution mode for DieHard large objects.
 *
 * When the mode is active, every large-object mapping used through the
 * DieHard LargeHeap path is laid out as
 *
 *   [ inaccessible front page ][ read/write data region ][ inaccessible back page ]
 *
 * with the user pointer pointing at the start of the data region.  When a
 * SIGSEGV/SIGBUS fault lands in either guard page of a stable live object,
 * the installed signal handler writes one fixed-layout record to the
 * caller-supplied non-blocking pipe and then hands the signal back to the
 * disposition that was in effect before @ref diehard_guard_begin.
 *
 * The mode is opt-in and process-global:
 *
 *   - @ref diehard_guard_begin must be called before the first guarded
 *     allocation; a second concurrent active session is rejected.
 *   - @ref diehard_guard_end succeeds only after every guarded object has
 *     been freed and no mapper call is in flight; otherwise the mode stays
 *     active and -1 is returned.
 *   - When the mode is not active (never begun, or successfully ended),
 *     the LargeHeap mapper behaves exactly like the original direct
 *     MmapWrapper path.
 *
 * The wire record is 56 bytes, written with a single write(2) call.  All
 * integer fields are little-endian?  No: the fields are stored in the host
 * byte order of the reporting process; the record is intended for a
 * parent/child pair built from the same sources on the same platform.
 */

#ifndef DIEHARD_GUARD_API_H
#define DIEHARD_GUARD_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Wire format version for @ref diehard_guard_record_t. */
#define DIEHARD_GUARD_RECORD_VERSION 1u

/** The fault address fell in the inaccessible page immediately before the data region. */
#define DIEHARD_GUARD_SIDE_FRONT 1u

/** The fault address fell in the inaccessible page immediately after the data region. */
#define DIEHARD_GUARD_SIDE_BACK  2u

/**
 * @brief One fault-attribution record.
 *
 * Field order and widths are part of the ABI; the struct has no padding
 * on any supported platform (six uint64_t followed by two uint32_t).
 */
typedef struct diehard_guard_record {
    uint64_t version;         /**< Always DIEHARD_GUARD_RECORD_VERSION. */
    uint64_t allocation_id;  /**< Process-local id, monotonic from 1, never reused. */
    uint64_t user;           /**< User pointer = start of the read/write data region. */
    uint64_t size;           /**< Request size as received by LargeHeap. */
    uint64_t extent;         /**< Data-region span after runtime-page rounding. */
    uint64_t fault;          /**< siginfo->si_addr of the faulting access. */
    uint32_t side;           /**< DIEHARD_GUARD_SIDE_FRONT / _BACK. */
    uint32_t signal;         /**< Signal number that was handled (SIGSEGV/SIGBUS). */
} diehard_guard_record_t;

/* Compile-time layout guarantees (C++ consumers also get static checks
 * in guard_api.cpp). */
typedef char diehard_guard_record_size_check[
    sizeof(diehard_guard_record_t) == 56 ? 1 : -1];

/**
 * @brief Activate guard-page attribution and install the signal handlers.
 *
 * Reserves @p max_live attribution slots (one per simultaneously live
 * guarded object) and installs SIGSEGV/SIGBUS handlers.  @p report_fd must
 * be the write end of a non-blocking pipe and must stay open until
 * @ref diehard_guard_end returns.
 *
 * If the current SIGSEGV/SIGBUS disposition is SIG_IGN or carries
 * SA_RESETHAND/SA_NODEFER for either signal, the call is rejected and no
 * partial configuration is left behind.  All validation and resource
 * allocation happens before the new handlers are installed; an installation
 * failure rolls the already-installed signal back.
 *
 * @return 0 on success; -1 on failure with errno set (EINVAL, EBUSY,
 *         EPERM, ENOMEM, ...).
 */
int diehard_guard_begin(int report_fd, size_t max_live);

/**
 * @brief Deactivate the mode, restore the original signal actions and
 *        release the slot table.
 *
 * Succeeds only when no guarded object is live and no guard mapper
 * allocation/free call is in progress.  On failure the current mode is
 * retained and -1 is returned with errno set to EBUSY (or ESRCH if the
 * mode was never active).
 */
int diehard_guard_end(void);

/** @return 1 while the guard mode is active, 0 otherwise. */
int diehard_guard_active(void);

/**
 * @brief Mapper entry point used by the LargeHeap integration.
 *
 * With the mode active this creates the three-part guard layout, records
 * the object in a slot and returns the data-region pointer; on slot
 * exhaustion or mapping failure it returns NULL (never a silent fallback).
 * With the mode inactive it delegates to the original MmapWrapper::map.
 *
 * The size argument is exactly the size received by LargeHeap (the
 * production ANSIWrapper has already normalized zero/too-small requests
 * and aligned the size to 16 bytes).
 */
void * diehard_guard_mapper_map(size_t requested_size);

/**
 * @brief Mapper release entry point used by the LargeHeap integration.
 *
 * For a guarded object this unmaps the whole three-part mapping and
 * releases its slot immediately.  For any other pointer it delegates to
 * the original MmapWrapper::unmap.
 */
void diehard_guard_mapper_unmap(void * user_ptr, size_t received_size);

#ifdef __cplusplus
} /* extern "C" */

/*
 * Mapper adapter so that code which already uses LargeHeap<Mapper> directly
 * can opt into the same mode without writing its own allocator:
 *
 *   #include "guard_api.h"
 *   #include "largeheap.h"
 *   LargeHeap<diehard_guard::GuardMapper> heap;
 *   void * p = heap.malloc(4096);
 *   heap.free(p);
 *
 * The runtime behavior is entirely driven by diehard_guard_begin/end.
 */
namespace diehard_guard {

struct GuardMapper {
    /* The data pointer is aligned to the runtime page size (>= 4 KiB and
     * a power of two); 4096 is the portable compile-time alignment that
     * satisfies every Heap-Layers alignment gcd check. */
    enum { Alignment = 4096UL };

    static inline void * map(size_t requested_size) {
        return diehard_guard_mapper_map(requested_size);
    }

    static inline void unmap(void * user_ptr, size_t received_size) {
        diehard_guard_mapper_unmap(user_ptr, received_size);
    }
};

} /* namespace diehard_guard */

#endif /* __cplusplus */

#endif /* DIEHARD_GUARD_API_H */
