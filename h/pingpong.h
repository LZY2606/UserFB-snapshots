#ifndef SP_PINGPONG_H
#define SP_PINGPONG_H

/* Stereo ping-pong delay with sample-accurate delay-time changes.
 * The struct is opaque; use sp_pingpong_create() to allocate one. */
typedef struct sp_pingpong sp_pingpong;

int sp_pingpong_create(sp_pingpong **p);
int sp_pingpong_destroy(sp_pingpong **p);
int sp_pingpong_init(sp_data *sp, sp_pingpong *p,
        unsigned max_frames, double initial_frames, double feedback);
int sp_pingpong_change(sp_pingpong *p,
        double delay_frames, unsigned fade_frames);
int sp_pingpong_compute(sp_data *sp, sp_pingpong *p,
        const SPFLOAT in[2], SPFLOAT out[2]);

#endif
