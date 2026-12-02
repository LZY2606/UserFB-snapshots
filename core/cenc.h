/*****************************************************************************
 * core/cenc.h
 *****************************************************************************
 * CENC (ISO/IEC 23001-7 "Common Encryption") passthrough support for the
 * fragmented MP4 muxing chain of L-SMASH.
 *
 * This header is public: it is the only interface an application needs in
 * order to mark an existing avc1/mp4a sample description as a CENC 'cenc'
 * protected description and to append samples carrying their already
 * prepared ciphertext together with the per-sample auxiliary information
 * (IV and optional subsample ranges).
 *
 * The library does NOT perform encryption, decryption, license requests,
 * key rotation, constant-IV signalling or CBCS pattern encryption.  It
 * only encapsulates the caller-supplied protected sample data and the
 * auxiliary records into ISO Base Media boxes (encv/enca sample entries
 * with sinf/frma/schm/schi/tenc in the initialization segment and
 * senc/saiz/saio in every protected non-empty track fragment).
 *
 * Ownership
 * ---------
 *  - The lsmash_sample_t passed to lsmash_append_cenc_sample() is owned by
 *    the library after a successful call, exactly as for
 *    lsmash_append_sample(); the caller must not delete it.  On failure
 *    the sample is not taken over and remains owned by the caller.
 *  - The KID given to lsmash_set_cenc_protection(), the IV and the
 *    subsample array given to lsmash_append_cenc_sample() are copied by
 *    the library; the caller may modify or release them immediately after
 *    the call returns.
 *
 * This file is available under the same ISC license as the rest of L-SMASH.
 *****************************************************************************/

#ifndef LSMASH_CENC_H
#define LSMASH_CENC_H

#include "lsmash.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One clear/encrypted byte range inside a protected sample.
 * The sum of (clear_bytes + encrypted_bytes) over all subsamples of a
 * sample must equal the total length of that sample. */
typedef struct lsmash_cenc_subsample
{
    uint16_t clear_bytes;       /* number of leading clear bytes in this subsample */
    uint32_t encrypted_bytes;   /* number of encrypted bytes in this subsample */
} lsmash_cenc_subsample_t;

/* Auxiliary information for one CENC sample.
 *
 * iv              : the 8-byte per-sample initialization vector
 *                   (Per_Sample_IV_Size is fixed to 8 by this implementation).
 * subsample_count : number of subsample records.  Zero means the whole
 *                   sample is protected (no subsample records are written
 *                   for this sample).
 * subsamples      : array of subsample_count records; may be NULL only when
 *                   subsample_count is zero. */
typedef struct lsmash_cenc_sample_info
{
    uint8_t                              iv[8];
    uint16_t                             subsample_count;
    const lsmash_cenc_subsample_t       *subsamples;
} lsmash_cenc_sample_info_t;

/* Mark the sample description 'entry' of 'track' as a CENC protected
 * description using the 'cenc' scheme, version 0x00010000,
 * Per_Sample_IV_Size = 8 and the given 16-byte default_KID.
 *
 * This is accepted only while the initialization segment (moov) has not
 * been output yet and the description has not accepted any sample.  The
 * description must originally be an avc1 (video) or mp4a (audio) entry; it
 * is written as encv or enca respectively and keeps its original codec
 * configuration, wrapped by a sinf box.
 *
 * Setting the same KID repeatedly on the same (track, entry) succeeds and
 * is idempotent.  A different KID on an already configured entry, an
 * unsupported codec mode, an invalid argument or a call after the accepted
 * window returns a negative LSMASH_ERR_* value and changes nothing.
 *
 * Return 0 on success, a negative value otherwise. */
int lsmash_set_cenc_protection
(
    lsmash_root_t               *root,
    uint32_t                      track,
    uint32_t                      entry,
    const uint8_t                 kid[16]
);

/* Append one sample that already contains protected (ciphertext) data and
 * its CENC auxiliary information.
 *
 * The sample's index selects the sample description; it must refer to a
 * description previously configured with lsmash_set_cenc_protection().
 * The auxiliary records are emitted, in track decode order across all
 * track runs of the fragment, into a senc box together with saiz/saio.
 * Every non-empty track fragment uses exactly one sample description:
 * attempting to switch the description inside an open fragment is
 * rejected before the sample is taken over.
 *
 * Invalid parameters, an info/subsample length mismatch, an auxiliary
 * record that would not fit into the 8-bit saiz entry size or any other
 * validation failure returns a negative value without taking ownership of
 * the sample and without modifying the sample pool, timeline, auxiliary
 * queue or output bytes.
 *
 * After success the sample ownership follows lsmash_append_sample()
 * (the library frees the sample), while info, its subsample array and the
 * KID are copied by the library.
 *
 * Return 0 on success, a negative value otherwise. */
int lsmash_append_cenc_sample
(
    lsmash_root_t                      *root,
    uint32_t                            track,
    lsmash_sample_t                   *sample,
    const lsmash_cenc_sample_info_t   *info
);

#ifdef __cplusplus
}
#endif

#endif /* LSMASH_CENC_H */
