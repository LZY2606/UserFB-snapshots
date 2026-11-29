/*
** Copyright (c) 2002-2026
**
** This code is released under 2-clause BSD license. Please see the
** file at : https://github.com/libsndfile/libsamplerate/blob/master/COPYING
*/

/*
** Private definitions shared between src_sinc.c and the persistent
** checkpoint implementation in src_checkpoint.c. Not a public header.
*/

#ifndef SRC_SINC_H
#define SRC_SINC_H

#include "common.h"

#define	SINC_MAGIC_MARKER	MAKE_MAGIC (' ', 's', 'i', 'n', 'c', ' ')

/* Customise max channels from Kconfig. */
#ifndef CONFIG_CHAN_NR
#define MAX_CHANNELS			128
#else
#define MAX_CHANNELS 			CONFIG_CHAN_NR
#endif

typedef int32_t increment_t ;
typedef float	coeff_t ;


typedef struct
{	int		sinc_magic_marker ;

	long	in_count, in_used ;
	long	out_count, out_gen ;

	int		coeff_half_len, index_inc ;

	double	src_ratio, input_index ;

	coeff_t const	*coeffs ;

	int		b_current, b_end, b_real_end, b_len ;

	/* Sure hope noone does more than 128 channels at once. */
	double left_calc [MAX_CHANNELS], right_calc [MAX_CHANNELS] ;

	float	*buffer ;
} SINC_FILTER ;

/*
** Coefficient table accessors implemented in src_sinc.c so that the
** checkpoint code can identify and validate converter tables without
** re-including the file-scope static coefficient arrays.
*/
int					sinc_converter_type_of (const SINC_FILTER *filter) ;
const coeff_t *		sinc_coeff_table (int converter_type) ;
int					sinc_coeff_half_len_of (int converter_type) ;
int					sinc_coeff_increment_of (int converter_type) ;
int					sinc_converter_is_enabled (int converter_type) ;

#endif /* SRC_SINC_H */
