/*
 *  abr_feedback.h -- internal ABR closed-loop feedback declarations
 *
 *  Copyright (c) 2026 LAME project
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 59 Temple Place - Suite 330,
 * Boston, MA 02111-1307, USA.
 */

#ifndef LAME_ABR_FEEDBACK_H
#define LAME_ABR_FEEDBACK_H

#include "encoder.h"
#include "util.h"

/*
 * Called by lame_init_params() once the VBR min/max bitrates are known.
 * Only reached when the caller asked for feedback and the mode is vbr_abr;
 * otherwise lame_init_params() rejects the request.
 */
void    abr_feedback_init(lame_internal_flags * gfc);

/*
 * Called at the end of lame_encode_mp3_frame(), after the frame's header
 * and side information have been formatted.  The frame size is taken
 * from getframebits(), i.e. the physical on-wire size of this very frame
 * (header, CRC, side info, main data and padding), so reservoir
 * borrowing and delayed copy_buffer() delivery never get booked onto
 * another frame.
 */
void    abr_feedback_frame_end(lame_internal_flags * gfc);

/*
 * Multiplier for the ABR per-frame mean bit budget.  Returns 1.0 when
 * feedback is disabled.  The signed accumulated error is spread over a
 * fixed response window of frame budgets; psychoacoustics, MDCT and the
 * bit reservoir keep working unchanged.
 */
FLOAT   abr_feedback_budget_factor(lame_internal_flags const * gfc);

/* lame_encode_flush() has finished the instance, no more frames allowed */
void    abr_feedback_mark_ended(lame_internal_flags * gfc);

#endif /* LAME_ABR_FEEDBACK_H */
