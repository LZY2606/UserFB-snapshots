#ifndef DH_GUARD_API_H
#define DH_GUARD_API_H

/*
 * Guarded large-object mode.
 *
 * The mode places an inaccessible guard page immediately before and
 * immediately after every large allocation and reports faults that land
 * in those guard pages to a caller-supplied non-blocking pipe.  The
 * report identifies the allocation whose guard page was hit so that a
 * heap overflow can be mapped back to the request that owns it.
 *
 * This header is usable from both C and C++.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Enter guarded large-object mode.
 *
 * report_fd must be the write end of a non-blocking pipe and must stay
 * open until diehard_guard_end() succeeds.  max_live slots are reserved
 * for live guarded objects; an allocation that cannot obtain a slot (or
 * cannot map its guarded region) fails with NULL.
 *
 * Returns 0 on success and -1 on failure.  On failure no part of the
 * mode is left installed.  begin fails if the mode is already active.
 */
int diehard_guard_begin(int report_fd, size_t max_live);

/*
 * Leave guarded large-object mode.
 *
 * Succeeds only when there are no live guarded objects and no concurrent
 * allocation/free/query calls.  On success the original SIGSEGV/SIGBUS
 * dispositions are restored and management storage is released.  On
 * failure the mode is left untouched.
 *
 * Returns 0 on success and -1 on failure.
 */
int diehard_guard_end(void);

/*
 * Fixed wire layout of one fault report.  A handler performs exactly one
 * write() of this many bytes.  Reports may be dropped if the pipe is full.
 *
 * version      == 1 (DIEHARD_GUARD_REPORT_VERSION)
 * allocation_id  monotonically increasing identity of the live allocation
 * user           value returned to the allocator's caller
 * size           requested size recorded for this allocation
 * extent         page-rounded size of the accessible data region
 * fault          address that faulted (siginfo_t::si_addr)
 * side           1 = accessible data region is above the fault (front guard)
 *                2 = accessible data region is below the fault (back guard)
 * signal         SIGSEGV or SIGBUS
 */
struct diehard_guard_report {
  uint64_t version;
  uint64_t allocation_id;
  uint64_t user;
  uint64_t size;
  uint64_t extent;
  uint64_t fault;
  uint32_t side;
  uint32_t signal;
};

#define DIEHARD_GUARD_REPORT_VERSION 1u
#define DIEHARD_GUARD_SIDE_FRONT 1u
#define DIEHARD_GUARD_SIDE_BACK 2u

#ifdef __cplusplus
} /* extern "C" */
#endif

#ifdef __cplusplus

#include <cstddef>

namespace diehard_guard {

/*
 * Internal glue used by LargeHeap<Mapper, Guarded>.  These functions are
 * implemented in src/source/guard_api.cpp.
 *
 * allocate: returns true when the mode is active and the request was
 * handled by the guard allocator; *out is then the result (which may be
 * NULL on slot exhaustion or mapping failure).  Returns false when the
 * mode is inactive so the caller must use its normal path.
 *
 * deallocate: returns true when the mode was active and the call was
 * examined.  *owned says whether the pointer belonged to a live guarded
 * allocation (and was unmapped).  If *owned is false the caller should
 * try its normal free path.
 *
 * get_size: returns true when the mode was active and ptr belonged to a
 * live guarded allocation, with the recorded request size in *out.
 */
bool allocate(std::size_t sz, void ** out) noexcept;
bool deallocate(void * ptr, bool * owned) noexcept;
bool get_size(void * ptr, std::size_t * out) noexcept;

/* True while guarded mode is installed and usable. */
bool is_active() noexcept;

/* If the mode is active, stores the report fd and returns true. */
bool report_fd(int32_t * out) noexcept;

} // namespace diehard_guard

static_assert(sizeof(diehard_guard_report) == 56,
              "guard report wire layout must stay fixed");
static_assert(offsetof(diehard_guard_report, version) == 0,
              "guard report field order");
static_assert(offsetof(diehard_guard_report, side) == 48,
              "guard report field order");

#endif /* __cplusplus */

#endif /* DH_GUARD_API_H */
