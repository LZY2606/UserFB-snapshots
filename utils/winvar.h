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


/* Population variance of n values, computed directly from the window. */
static TI_REAL ti_winvar(TI_REAL const *x, int n) {
    TI_REAL mean = 0.0;
    TI_REAL ss = 0.0;
    int j;
    for (j = 0; j < n; ++j) mean += x[j];
    mean /= n;
    for (j = 0; j < n; ++j) {
        const TI_REAL d = x[j] - mean;
        ss += d * d;
    }
    return ss / n;
}


#endif /*__WINVAR_H__*/
