/*
Field picture pair mode for y262.

This module implements the b_field_picture_pairs configuration: every
y262_push_input_picture() call still receives a full size interlaced
three plane frame, but the encoder extracts the two parity fields and
emits two real MPEG-2 field pictures (two picture start codes / picture
coding extensions with picture_structure TOP_FIELD or BOTTOM_FIELD)
sharing one temporal_reference.

It is deliberately self contained: it reuses the y262 function toolbox
(DCT/IDCT, quantization, motion compensation, SAD/SATD and the MPEG-2
VLC tables/writers) but owns the field geometry, the pair reference
management and the callback numbering.
*/

#ifndef Y262_FIELD_PAIR_H
#define Y262_FIELD_PAIR_H

#include <stdint.h>
#include "y262api.h"

struct y262_s;

typedef struct y262_field_pair_s y262_field_pair_t;

/* creates the field pair encoder state for an initialized y262 context */
y262_field_pair_t *y262_field_pair_create( struct y262_s *ps_y262 );

/* frees all field pair state (does not free the y262 context) */
void y262_field_pair_destroy( y262_field_pair_t *fp );

/*
push one full interlaced input frame, or NULL to flush.
Returns Y262_PUSH_INPUT_CONTINUE / Y262_PUSH_INPUT_FLUSHED /
Y262_PUSH_INPUT_ERR_ARG exactly like y262_push_input_picture.
*/
int32_t y262_field_pair_push( y262_field_pair_t *fp,
                              y262_input_picture_t *ps_picture,
                              int32_t i_pon );

/*
Read-only test observation point (not part of the public y262api.h ABI):
records the per macroblock decisions of the most recently encoded field
pair so the test build can cross-check reference identity and numbering
against its own bitstream parser.  The normal library build exposes the
symbol as an internal helper but the public configuration/API is unchanged.
*/
#define Y262_FP_OBS_MB_MAX 4096
typedef struct {
	int32_t i_frame;       /* input frame index (pair) */
	int32_t i_field;        /* 0 = first coded field, 1 = second */
	int32_t i_structure;   /* PICTURE_CODING_STRUCTURE_TOP/BOTTOM */
	int32_t i_mb_x;
	int32_t i_mb_y;        /* field macroblock row */
	int32_t b_intra;
	int32_t i_field_select;
	int32_t i_mv_x;        /* half sample field units */
	int32_t i_mv_y;
	int32_t i_ref_kind;    /* 0 = previous pair same parity, 1 = previous pair opposite,
	                           2 = current pair first field */
} y262_field_pair_mb_obs_t;

typedef struct {
	int32_t i_pairs;
	int32_t i_fields;
	int32_t i_recons;
	int32_t i_last_pon;
	int32_t i_last_don;
	int64_t i64_pair_clock; /* one tick per input frame/pair */
	int32_t i_num_mb;
	y262_field_pair_mb_obs_t s_mb[ Y262_FP_OBS_MB_MAX ];
} y262_field_pair_obs_t;

int32_t y262_field_pair_observe( void *p_y262, y262_field_pair_obs_t *ps_obs );

#endif /* Y262_FIELD_PAIR_H */
