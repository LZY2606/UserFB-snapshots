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


#ifndef __WINVAR_H__
#define __WINVAR_H__


/*
 * Stable rolling mean and population variance for a fixed-length window.
 *
 * The classic rolling formula
 *
 *     var = sum(x^2)/n - (sum(x)/n)^2
 *
 * cancels two large nearly-equal numbers whenever the price level is far
 * above the window's own dispersion (e.g. prices near 2,000,000 with
 * 0.01 ticks).  That destroys the result or produces small negative
 * values; repairing it by recomputing the whole window on every suspect
 * window is O(n*period) and makes long periods far too slow.
 *
 * Instead each window is expressed relative to its oldest sample, which
 * is itself a member of the window: d[j] = x[start+j] - x[start].
 * Those differences are small numbers and nearby-double subtraction is
 * exact (Sterbenz), so the moments
 *
 *     da = sum(d[j])
 *     db = sum(d[j]^2)
 *
 * stay in the window's own scale.  The window mean and variance are
 *
 *     mean = x[start] + da/n
 *     var  = db/n - (da/n)^2
 *
 * and shifting the window by one bar updates da/db with the exact shift
 * identities below, giving O(1) work per bar independent of the period.
 *
 * A run-length counter detects windows whose samples are all bit-identical
 * (trading halts).  Such windows are reported as exactly zero statistics
 * rather than tiny rounding residues, and the carried moments are reset to
 * the exact flat state so the first bar after a halt is handled exactly.
 */

typedef struct {
    TI_REAL anchor; /* Oldest sample of the current window, x[start]. */
    TI_REAL da;    /* Sum of (x[j] - anchor) over the current window. */
    TI_REAL db;    /* Sum of (x[j] - anchor)^2 over the current window. */
    int run;        /* Length of the equal-value run ending at the newest sample. */
    int flat;       /* Non-zero when every sample of the current window is equal. */
    int sync_left;  /* Advances until the next direct raw-window re-synchronization. */
} ti_winroll;


/* Initialize the state for the window x[start .. start+period-1].
 * period must be >= 1 and the caller must provide at least start+period
 * readable samples. */
static inline void ti_winroll_init(ti_winroll *r, TI_REAL const *x, int start, int period) {
    const TI_REAL anchor = x[start];
    TI_REAL da = 0.0;
    TI_REAL db = 0.0;
    int run = 1;
    int j;

    for (j = 1; j < period; ++j) {
        const TI_REAL d = x[start + j] - anchor;
        da += d;
        db += d * d;
        if (x[start + j] == x[start + j - 1]) {
            ++run;
        } else {
            run = 1;
        }
    }

    r->anchor = anchor;
    r->run = run;
    r->flat = (run >= period);
    r->sync_left = period;

    if (r->flat) {
        /* All samples are exactly equal to anchor. */
        da = 0.0;
        db = 0.0;
    }

    r->da = da;
    r->db = db;
}


/* Advance from the window x[start .. start+period-1] to
 * x[start+1 .. start+period].  The caller must ensure the new sample
 * x[start+period] is readable and that another output window exists. */
static inline void ti_winroll_advance(ti_winroll *r, TI_REAL const *x, int start, int period) {
    const TI_REAL delta = x[start + 1] - x[start];
    const TI_REAL enter = x[start + period] - x[start + 1];
    const TI_REAL da_old = r->da;

    /* New anchor is x[start+1]; every overlapping deviation shifts by
     * -delta, and the entering bar contributes `enter`. */
    TI_REAL da = r->da - (TI_REAL)(period - 1) * delta + enter;
    TI_REAL db = r->db
               - 2.0 * delta * da_old
               + (TI_REAL)(period - 1) * delta * delta
               + enter * enter;

    if (x[start + period] == x[start + period - 1]) {
        ++r->run;
    } else {
        r->run = 1;
    }

    r->anchor = x[start + 1];
    r->flat = (r->run >= period);

    if (r->flat) {
        /* The whole new window is one constant value.  Drop the recurrence
         * residue and carry the exact zero moments. */
        da = 0.0;
        db = 0.0;
    }

    r->da = da;
    r->db = db;

    /* Re-synchronize from the raw window every `period` slides.  The shift
     * identities are exact in real arithmetic, but repeated floating-point
     * updates can drift on very long tapes; a direct evaluation bounds the
     * recurrence chain to at most period-1 steps and keeps tiny variances
     * (near-flat windows) accurate to the required relative tolerance.
     * The extra scans cost one window-length pass per period of output. */
    if (--r->sync_left <= 0) {
        ti_winroll_init(r, x, start + 1, period);
    }
}


/* Window mean. */
static inline TI_REAL ti_winroll_mean(const ti_winroll *r, TI_REAL inv_period) {
    return r->anchor + r->da * inv_period;
}


/* Population variance, always non-negative (exactly 0 for flat windows). */
static inline TI_REAL ti_winroll_var(const ti_winroll *r, TI_REAL inv_period) {
    const TI_REAL mean_dev = r->da * inv_period;
    TI_REAL v = r->db * inv_period - mean_dev * mean_dev;
    if (v < 0.0) {
        /* Only rounding noise can reach here for a non-flat window. */
        v = 0.0;
    }
    return v;
}


#endif /*__WINVAR_H__*/
