/* Test-only wipe observation probes.
 *
 * Included by src/monocypher.c only when TASK_WIPE_TEST is defined.
 * Production builds never see this header: no probe code is compiled
 * unless the observation switch is on.  The functions below are
 * implemented by tests/wipe_contract.c.  They add no public crypto
 * interface; they only let the test build observe, from the real C
 * call paths, what the real crypto_wipe erases and when.
 *
 * Observations carry only: call number, region identity, logical
 * length, and phase.  No key material, addresses, or unauthenticated
 * plaintext ever leaves the probe implementation.
 */
#ifndef TASK_WIPE_PROBE_H
#define TASK_WIPE_PROBE_H
#include <stddef.h>

/* Region identities (the "entity" a wipe or live check belongs to). */
#define TASK_REGION_STREAM_CTX  1 /* caller-owned incremental aead ctx */
#define TASK_REGION_AUTH_KEY    2 /* per-call authentication temp key  */
#define TASK_REGION_REAL_MAC    3 /* read-side auth comparison temp    */
#define TASK_REGION_ONESHOT_CTX 4 /* one-shot lock/unlock stack ctx    */

/* Observation phases. */
#define TASK_PHASE_LIVE  1 /* last protocol use done; region must be live */
#define TASK_PHASE_WIPED 2 /* real crypto_wipe completed; must be zeroed  */

/* Called while the region is still alive, after its last protocol use
 * and before its wipe: detects erasure before the last use. */
void task_wipe_live(int region, const void *data, size_t size);

/* Arms the identity (region + exact range) the next real crypto_wipe
 * call is expected to erase in this instance. */
void task_wipe_expect(int region, const void *data, size_t size);

/* Called from inside the real crypto_wipe once erasure completed,
 * over the exact range crypto_wipe was asked to erase. */
void task_wipe_wiped(const void *data, size_t size);

#endif
