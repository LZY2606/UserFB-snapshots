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

/*
  Optional on-demand switching between psychoacoustic models 3 and 4.

  The two models are advanced in lockstep on the same absolute frame
  number: every analysed frame is fed to both of them, each one reusing
  its own analysis memory and cached SMR.  Only the SMR of the currently
  selected model is handed to the (single) bit allocation and frame
  writing stage, so the rest of the encoder runs exactly once per frame.
*/

#include <stdlib.h>
#include <string.h>

#include "twolame.h"
#include "common.h"
#include "mem.h"
#include "psycho_3.h"
#include "psycho_4.h"
#include "psycho_switch.h"

/* Allocate and initialise the switcher. The preferred model must be 3 or 4
   and becomes the model used for the first analysed frame. */
psycho_switch_state *twolame_psy_switch_init(twolame_options * glopts, int preferred_model)
{
    psycho_switch_state *state;

    if (preferred_model != 3 && preferred_model != 4)
        return NULL;

    state = (psycho_switch_state *) TWOLAME_MALLOC(sizeof(psycho_switch_state));
    if (state == NULL)
        return NULL;

    state->psy3 = twolame_psycho_3_state_init(glopts);
    state->psy4 = twolame_psycho_4_init(glopts, glopts->samplerate_out);
    if (state->psy3 == NULL || state->psy4 == NULL) {
        twolame_psycho_4_deinit(&state->psy4);
        twolame_psycho_3_deinit(&state->psy3);
        TWOLAME_FREE(state);
        return NULL;
    }

    memset(state->smr3, 0, sizeof(state->smr3));
    memset(state->smr4, 0, sizeof(state->smr4));
    memset(state->sam4, 0, sizeof(state->sam4));
    state->active_model = preferred_model;
    state->pending_model = preferred_model;
    state->pending_valid = 0;

    return state;
}

void twolame_psy_switch_deinit(psycho_switch_state ** statep)
{
    psycho_switch_state *state;

    if (statep == NULL || *statep == NULL)
        return;
    state = *statep;

    twolame_psycho_4_deinit(&state->psy4);
    twolame_psycho_3_deinit(&state->psy3);
    TWOLAME_FREE(state);
    *statep = NULL;
}

/* Queue the model to use for the next *analysed* frame. Only legal model
   numbers are accepted; an illegal request leaves any earlier request (or
   the currently active model) untouched and returns an error. Multiple
   legal requests before the next analysis simply overwrite each other, so
   the last legal request wins. */
int twolame_psy_switch_request(psycho_switch_state * state, int model)
{
    if (state == NULL || (model != 3 && model != 4))
        return -1;

    state->pending_model = model;
    state->pending_valid = 1;
    return 0;
}

int twolame_psy_switch_active_model(psycho_switch_state * state)
{
    if (state == NULL)
        return -1;
    return state->active_model;
}

/* Advance both psycho models by one analysed frame and return the SMR of
   the selected model. The selection takes effect here, i.e. when a full
   1152-sample frame is actually analysed; any pending request is consumed
   at the same time. */
void twolame_psy_switch_analyze(twolame_options * glopts,
                                short int buffer[2][1152], FLOAT max_sc[2][32], FLOAT smr[2][32])
{
    psycho_switch_state *state = glopts->psy_switch;
    int nch = glopts->num_channels_out;
    int ch, sb;

    if (state->pending_valid) {
        state->active_model = state->pending_model;
        state->pending_valid = 0;
    }

    /* Both models see every frame, keeping independent analysis histories. */
    twolame_psycho_3_analyze(glopts, state->psy3, buffer, max_sc, state->smr3);
    /* Mirror encode_frame(), which hands psycho model 4 a saved-input buffer
       cleared at every frame. */
    memset(state->sam4, 0, sizeof(state->sam4));
    twolame_psycho_4_analyze(glopts, state->psy4, buffer, state->sam4, state->smr4);

    /* The selected model's SMR feeds the single bit allocation stage. */
    if (state->active_model == 4) {
        for (ch = 0; ch < nch; ch++)
            for (sb = 0; sb < SBLIMIT; sb++)
                smr[ch][sb] = state->smr4[ch][sb];
    } else {
        for (ch = 0; ch < nch; ch++)
            for (sb = 0; sb < SBLIMIT; sb++)
                smr[ch][sb] = state->smr3[ch][sb];
    }
}

/* On a quick-mode non-analysis frame, reuse the cached SMR of the currently
   selected model. Analysis cadence is shared (one absolute frame counter),
   while each model keeps reusing its own cache. Both channel slots are
   copied (the second one is simply unused when encoding mono). */
void twolame_psy_switch_reuse(psycho_switch_state * state, FLOAT smr[2][32])
{
    int ch, sb;

    if (state->active_model == 4) {
        for (ch = 0; ch < 2; ch++)
            for (sb = 0; sb < SBLIMIT; sb++)
                smr[ch][sb] = state->smr4[ch][sb];
    } else {
        for (ch = 0; ch < 2; ch++)
            for (sb = 0; sb < SBLIMIT; sb++)
                smr[ch][sb] = state->smr3[ch][sb];
    }
}
