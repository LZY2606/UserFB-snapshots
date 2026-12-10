/*
 * Tulip Indicators
 * https://tulipindicators.org/
 * Copyright (c) 2010-2017 Tulip Charts LLC
 * Lewis Van Winkle (LV@tulipcharts.org)
 *
 * This file is part of Tulip Indicators.
 *
 * Tulip Indicators is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * Tulip Indicators is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with Tulip Indicators.  If not, see <http://www.gnu.org/licenses/>.
 *
 */

#include "../indicators.h"
#include "../utils/winvar.h"



int ti_vidya_start(TI_REAL const *options) {
    return ((int)(options[1])) - 2;
}


/* VIDA smoothing coefficient: alpha times the ratio of the short-window
 * to long-window standard deviations.  When the long window is constant
 * (e.g. a trading halt), the short suffix is constant as well and the
 * 0/0 ratio is taken as zero so the line holds its previous value and no
 * NaN or infinity can reach the recursion. */
static inline TI_REAL ti_vidya_k(const ti_winroll *short_window,
                                 const ti_winroll *long_window,
                                 TI_REAL inv_short, TI_REAL inv_long,
                                 TI_REAL alpha) {
    const TI_REAL long_var = ti_winroll_var(long_window, inv_long);

    if (long_var == 0.0) {
        return 0.0;
    }

    const TI_REAL short_var = ti_winroll_var(short_window, inv_short);
    TI_REAL k = sqrt(short_var) / sqrt(long_var);
    if (k != k) k = 0.0; /* Defensive: never propagate NaN. */

    return k * alpha;
}


int ti_vidya(int size, TI_REAL const *const *inputs, TI_REAL const *options, TI_REAL *const *outputs) {
    const TI_REAL *input = inputs[0];

    const int short_period = (int)options[0];
    const int long_period = (int)options[1];
    const TI_REAL alpha = options[2];

    TI_REAL *output = outputs[0];

    if (short_period < 1) return TI_INVALID_OPTION;
    if (long_period < short_period) return TI_INVALID_OPTION;
    if (long_period < 2) return TI_INVALID_OPTION;
    if (alpha < 0.0 || alpha > 1.0) return TI_INVALID_OPTION;
    if (size <= ti_vidya_start(options)) return TI_OKAY;

    const TI_REAL inv_short = 1.0 / (TI_REAL)short_period;
    const TI_REAL inv_long = 1.0 / (TI_REAL)long_period;

    /* The first output is seeded with the bar at long_period-2. */
    TI_REAL val = input[long_period - 2];
    *output++ = val;

    /* With only long_period-1 samples the seed is the sole output. */
    if (size < long_period) {
        assert(output - outputs[0] == size - ti_vidya_start(options));
        return TI_OKAY;
    }

    ti_winroll short_window;
    ti_winroll long_window;

    /* At bar long_period-1 the long window is input[0..long_period-1]
     * and the short window is its suffix input[long_period-short_period..
     * long_period-1]. */
    ti_winroll_init(&long_window, input, 0, long_period);
    ti_winroll_init(&short_window, input, long_period - short_period, short_period);

    {
        const TI_REAL k = ti_vidya_k(&short_window, &long_window,
                                     inv_short, inv_long, alpha);
        val = (input[long_period - 1] - val) * k + val;
        *output++ = val;
    }

    for (int i = long_period; i < size; ++i) {
        /* The states currently hold the windows ending at i-1; advance
         * them to the windows ending at i. */
        ti_winroll_advance(&long_window, input, i - long_period, long_period);
        ti_winroll_advance(&short_window, input, i - short_period, short_period);

        const TI_REAL k = ti_vidya_k(&short_window, &long_window,
                                     inv_short, inv_long, alpha);
        val = (input[i] - val) * k + val;

        *output++ = val;
    }

    assert(output - outputs[0] == size - ti_vidya_start(options));
    return TI_OKAY;
}
