/*
 * pingpong.h - Stereo ping-pong delay with sample-accurate beat changes.
 *
 * The delay length is expressed in samples (frames), so a tempo change can
 * land on a fractional position between two adjacent delay-line samples.
 * Both channels share the same delay automation; the feedback path bounces
 * each channel's wet signal into the opposite channel's history.
 *
 * The sp_pingpong type is opaque: allocate it with sp_pingpong_create() and
 * release it with sp_pingpong_destroy().
 */

#ifndef SP_PINGPONG_H
#define SP_PINGPONG_H

typedef struct sp_pingpong sp_pingpong;

/* Allocate / free the opaque module instance. */
int sp_pingpong_create(sp_pingpong **pp);
int sp_pingpong_destroy(sp_pingpong **pp);

/*
 * Initialize the delay lines.
 *   max_frames     : largest supported delay length in samples (>= 1)
 *   initial_frames : initial delay length in samples, 1 <= d <= max_frames
 *   feedback       : fixed feedback gain, must satisfy |feedback| < 1
 */
int sp_pingpong_init(sp_data *sp, sp_pingpong *pp,
        unsigned max_frames, double initial_frames, double feedback);

/*
 * Request a new delay length. The request takes effect at the next
 * sp_pingpong_compute() call.
 *   fade_frames == 0 : jump to delay_frames immediately
 *   fade_frames == N : crossfade from the current delay to delay_frames
 *                      over the next N frames; fade frame j (1..N) reads the
 *                      new delay with weight j/N and the old delay with
 *                      weight 1 - j/N.
 * Requests made while a fade is running replace the queued request; only the
 * last legal request is kept and it starts the frame after the running fade
 * completes. Illegal arguments return SP_NOT_OK and leave all state unchanged.
 * delay_frames must be finite, >= 1 and <= max_frames.
 */
int sp_pingpong_change(sp_pingpong *pp, double delay_frames,
        unsigned fade_frames);

/*
 * Process one stereo frame. in[2] and out[2] may alias the same array.
 * out receives the pure wet ping-pong signal (the input is never copied to
 * the output). Each channel history is written exactly once per frame after
 * both wet taps have been read.
 */
int sp_pingpong_compute(sp_data *sp, sp_pingpong *pp,
        const SPFLOAT in[2], SPFLOAT out[2]);

#endif /* SP_PINGPONG_H */
