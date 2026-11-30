/* See COPYING file for copyright and license details. */

#ifndef EBUR128_DIALOG_H_
#define EBUR128_DIALOG_H_

/** \file ebur128_dialog.h
 *  \brief Dialogue-gated integrated loudness measurement.
 *
 *  Measures the loudness of the dialogue portions of a programme. Along the
 *  original programme clock, a 400 ms window closes every 100 ms (75%
 *  overlap, exactly like the BS.1770 gating blocks). A window is selected
 *  only when at least `min_percent` percent of its frames carry the dialogue
 *  flag; the loudness of the window is nevertheless computed from the
 *  complete, uncut sound inside it, so the K-weighting filter history and the
 *  observation window boundaries are never disturbed. Selected windows then
 *  pass through the usual absolute gate (-70 LUFS) and relative gate (10 LU
 *  below the mean energy of the windows above the absolute gate). Tail audio
 *  that does not complete a full 400 ms window is never settled.
 */

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

/** Opaque state of a dialogue-gated loudness measurement. */
typedef struct ebur128_dialog ebur128_dialog;

/** \brief Create a dialogue-gated measurement state.
 *
 *  @param channels number of channels; 1 (mono) or 2 (stereo).
 *  @param rate sample rate in Hz; 44100 or 48000.
 *  @param min_percent minimum percentage of dialogue frames required for a
 *                     400 ms window to be selected, from 0 to 100 inclusive.
 *                     The threshold ratio is inclusive.
 *  @return an initialized state, or NULL on invalid parameters or allocation
 *          failure.
 */
ebur128_dialog*
ebur128_dialog_create(unsigned channels, unsigned rate, unsigned min_percent);

/** \brief Add interleaved PCM frames with a per-frame dialogue flag.
 *
 *  Every frame carries one flag byte: 0 means non-dialogue, 1 means
 *  dialogue. The whole block is validated before anything is consumed, so an
 *  illegal flag leaves the measurement state untouched. The audio itself is
 *  fed through the library's BS.1770 K-weighting filters continuously; the
 *  flags only decide which completed windows are selected.
 *
 *  @param st measurement state.
 *  @param interleaved interleaved PCM samples, `channels` doubles per frame.
 *  @param flags one flag byte per frame, all 0 or 1.
 *  @param frames number of frames (not samples).
 *  @return 0 on success, -1 on invalid arguments or allocation failure.
 */
int ebur128_dialog_add(ebur128_dialog* st,
                       const double* interleaved,
                       const unsigned char* flags,
                       size_t frames);

/** \brief Query the dialogue-gated integrated loudness.
 *
 *  Querying is purely observational: repeated or interleaved queries neither
 *  reset the filters nor settle the unfinished tail window.
 *
 *  @param st measurement state.
 *  @param lufs integrated loudness in LUFS, or negative infinity (-HUGE_VAL)
 *              when no window survived the gates.
 *  @param selected if non-NULL, receives the number of windows whose dialogue
 *                  coverage met the percentage threshold.
 *  @param gated if non-NULL, receives the number of selected windows that
 *                survived both the absolute and the relative gate.
 *  @return 0 on success, -1 on invalid arguments.
 */
int ebur128_dialog_query(const ebur128_dialog* st,
                         double* lufs,
                         size_t* selected,
                         size_t* gated);

/** \brief Destroy a measurement state. A NULL pointer is ignored. */
void ebur128_dialog_destroy(ebur128_dialog* st);

#ifdef __cplusplus
}
#endif

#endif /* EBUR128_DIALOG_H_ */
