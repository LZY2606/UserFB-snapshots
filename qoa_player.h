#ifndef QOA_PLAYER_H
#define QOA_PLAYER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque live QOA player.
 *
 * Frames are fed one at a time (no "qoaf" file header). Each frame is decoded
 * independently from its own header, so per-frame samplerate / channel changes
 * never leak state between frames. Decoded audio is resampled onto a global
 * 96000 ticks/second grid (device reads at even ticks, i.e. 48kHz stereo). */
typedef struct qoa_player qoa_player;

qoa_player *qoa_player_create(void);
void qoa_player_destroy(qoa_player *player);

/* Feed one complete QOA frame, beginning with its 8 byte frame header.
 * Only 24000/32000/48000 Hz with 1 or 2 channels are accepted.
 * Returns 0 on success, 1 when the two-frame queue is full, -1 on invalid
 * input or after qoa_player_finish(). Failures never advance the timeline. */
int qoa_player_feed(qoa_player *player, const unsigned char *data, size_t size);

/* Write up to capacity_frames interleaved stereo int16 frames; returns the
 * number of frames written, 0 when no further frame can be produced yet. */
size_t qoa_player_read(qoa_player *player, short *out, size_t capacity_frames);

/* Mark the input stream complete. Safe to call more than once. */
void qoa_player_finish(qoa_player *player);

#ifdef __cplusplus
}
#endif
#endif /* QOA_PLAYER_H */
