/*
	QOA streaming player.

	Feeds complete, self-contained QOA frames (starting at the frame header,
	without the "qoaf" file header) into a small queue and renders them on a
	fixed 96000 ticks/second grid as interleaved stereo PCM.

	SPDX-License-Identifier: MIT
*/

#ifndef QOA_PLAYER_H
#define QOA_PLAYER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct qoa_player qoa_player;

/* Create / destroy a player. qoa_player_create returns NULL on allocation
failure. */
qoa_player *qoa_player_create(void);
void qoa_player_destroy(qoa_player *player);

/* Feed exactly one complete QOA frame (frame header first, no file header).

	Returns 0 when the frame was accepted and decoded, 1 when the player
	already holds two frames awaiting delivery (backpressure; retry later),
	and -1 when the input is invalid or the player has been finished. Neither
	a failure nor backpressure advances playback time or changes the queue. */
int qoa_player_feed(qoa_player *player, const unsigned char *bytes, size_t size);

/* Write at most capacity_frames interleaved stereo frames to out and return
	the number written. Returns 0 when no further output can be produced (no
	buffered audio, or the grid is waiting for a frame that has not arrived
	yet). */
size_t qoa_player_read(qoa_player *player, int16_t *out, size_t capacity_frames);

/* Mark the end of input. May be called repeatedly. After this, read drains
	whatever remains, holding each frame's last sample for the rest of its
	own duration. Feeding afterwards returns -1. */
void qoa_player_finish(qoa_player *player);

#ifdef __cplusplus
}
#endif
#endif /* QOA_PLAYER_H */
