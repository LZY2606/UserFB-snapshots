/* See COPYING file for copyright and license details. */

#ifndef EBUR128_DIALOG_H_
#define EBUR128_DIALOG_H_

/** \file ebur128_dialog.h
 *  \brief Dialog-gated integrated loudness measurement.
 *
 *  Measures the integrated loudness of a programme while keeping the full
 *  audio in the measurement. A per-frame flag marks dialog frames. Every
 *  100 ms of the original programme clock closes a 400 ms window; a window is
 *  selected when at least `min_percent` of its frames are dialog frames. The
 *  loudness of a selected window is always computed from the complete audio
 *  in that window, so no frames are removed and the BS.1770 filter history is
 *  never disturbed. The selected windows are then gated with the regular
 *  absolute (-70 LUFS) and relative (-10 LU) gates.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** \brief Opaque dialog measurement state. */
typedef struct ebur128_dialog ebur128_dialog;

/** \brief Create a dialog-gated loudness measurement.
 *
 *  @param channels number of interleaved channels. Only 1 and 2 are supported.
 *  @param rate sample rate. Only 44100 and 48000 are supported.
 *  @param min_percent minimum dialog coverage of a window in percent. Values
 *         from 0 through 100 are accepted; a window whose coverage is exactly
 *         `min_percent` qualifies.
 *  @return an initialized state, or NULL on invalid parameters or memory
 *          allocation failure.
 */
ebur128_dialog* ebur128_dialog_create(unsigned channels,
                                      unsigned rate,
                                      unsigned min_percent);

/** \brief Add interleaved frames together with their dialog flags.
 *
 *  The whole block is validated before any frame is accepted. If any flag is
 *  neither 0 nor 1 the call fails and no frame or flag of the block is
 *  consumed, so the programme clock is not advanced.
 *
 *  @param state dialog measurement state.
 *  @param interleaved interleaved source frames.
 *  @param flags one dialog flag per frame (0 or 1).
 *  @param frames number of frames.
 *  @return
 *    - 0 on success.
 *    - -1 on invalid arguments or memory allocation failure.
 */
int ebur128_dialog_add(ebur128_dialog* state,
                       const double* interleaved,
                       const unsigned char* flags,
                       size_t frames);

/** \brief Query the current dialog-gated measurement.
 *
 *  Querying has no effect on the measurement: it can be repeated or
 *  interleaved with further calls to ebur128_dialog_add() without restarting
 *  the filter or finishing the measurement early.
 *
 *  @param state dialog measurement state.
 *  @param lufs dialog-gated integrated loudness in LUFS. Set to -HUGE_VAL
 *              when no window is available.
 *  @param selected number of windows whose dialog coverage qualified.
 *  @param gated number of selected windows that passed both energy gates.
 *  @return
 *    - 0 on success, also when no window is available yet.
 *    - -1 on invalid arguments.
 */
int ebur128_dialog_query(const ebur128_dialog* state,
                         double* lufs,
                         size_t* selected,
                         size_t* gated);

/** \brief Destroy a dialog measurement state.
 *
 *  @param state state to destroy. NULL is ignored.
 */
void ebur128_dialog_destroy(ebur128_dialog* state);

#ifdef __cplusplus
}
#endif

#endif /* EBUR128_DIALOG_H_ */
