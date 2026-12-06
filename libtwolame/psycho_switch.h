/*
 *  TwoLAME: an optimized MPEG Audio Layer Two encoder
 *
 *  Copyright (C) 2001-2004 Michael Cheng
 *  Copyright (C) 2004-2018 The TwoLAME Project
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

#ifndef TWOLAME_PSYCHO_SWITCH_H
#define TWOLAME_PSYCHO_SWITCH_H

psycho_switch_state *twolame_psy_switch_init(twolame_options * glopts, int preferred_model);
void twolame_psy_switch_deinit(psycho_switch_state ** statep);

/* Queue the model (3 or 4) for the next analysed frame.
   Returns 0 on acceptance, -1 for an illegal model number. */
int twolame_psy_switch_request(psycho_switch_state * state, int model);

/* Model selected for the current/last analysed frame. */
int twolame_psy_switch_active_model(psycho_switch_state * state);

void twolame_psy_switch_analyze(twolame_options * glopts,
                                short int buffer[2][1152], FLOAT max_sc[2][32], FLOAT smr[2][32]);
void twolame_psy_switch_reuse(psycho_switch_state * state, FLOAT smr[2][32]);

#endif

// vim:ts=4:sw=4:nowrap:
