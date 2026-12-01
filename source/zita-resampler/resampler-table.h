// ----------------------------------------------------------------------------
//
//  Copyright (C) 2006-2020 Fons Adriaensen <fons@linuxaudio.org>
//    
//  This program is free software; you can redistribute it and/or modify
//  it under the terms of the GNU General Public License as published by
//  the Free Software Foundation; either version 3 of the License, or
//  (at your option) any later version.
//
//  This program is distributed in the hope that it will be useful,
//  but WITHOUT ANY WARRANTY; without even the implied warranty of
//  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//  GNU General Public License for more details.
//
//  You should have received a copy of the GNU General Public License
//  along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
// ----------------------------------------------------------------------------


#ifndef __RESAMPLER_TABLE_H
#define __RESAMPLER_TABLE_H


#include <pthread.h>


#define ZITA_RESAMPLER_MAJOR_VERSION 1
#define ZITA_RESAMPLER_MINOR_VERSION 8


extern int zita_resampler_major_version (void);
extern int zita_resampler_minor_version (void);


class Resampler_mutex
{
private:

    friend class Resampler_table;

    Resampler_mutex (void) { pthread_mutex_init (&_mutex, 0); }
    ~Resampler_mutex (void) { pthread_mutex_destroy (&_mutex); }
    void lock (void) { pthread_mutex_lock (&_mutex); }
    void unlock (void) { pthread_mutex_unlock (&_mutex); }

    pthread_mutex_t  _mutex;
};


class Resampler_table
{
public:

    static void print_list (void);

    // Read-only access to a table's geometry and coefficients.  The
    // coefficient for phase row 'ph' (0..np) and tap 'm' (0..hl-1)
    // is the kernel value at a distance of m + ph/np taps.
    unsigned int hlen (void) const { return _hl; }
    unsigned int nphase (void) const { return _np; }
    float coeff (unsigned int ph, unsigned int m) const
    {
        return _ctab [ph * _hl + (_hl - 1 - m)];
    }

    // Internal factory used by ScrubResampler.  Builds (or shares) a
    // table with an explicit cutoff and the WIN_SCRUB window.  Unlike
    // create() the cutoff match is exact and the window type is part of
    // the identity, so tables of different cutoff frequencies are never
    // merged by the coarse comparison used for the legacy window.
    static Resampler_table *create_scrub (double f, unsigned int hl,
                                          unsigned int np);

private:

    Resampler_table (double fr, unsigned int hl, unsigned int np,
                     unsigned int win = WIN_FONS);
    ~Resampler_table (void);

    friend class Resampler;
    friend class VResampler;
    friend class ScrubResampler;

    // Window functions.  WIN_FONS is the original 0.384/0.500/0.116
    // window of Resampler and VResampler.  WIN_SCRUB is the equivalent
    // window used by ScrubResampler, built with an explicit cutoff.
    // The window type is part of a table's identity, so the coarse
    // cutoff comparison in create() can never merge two entries that
    // only agree approximately.
    enum Window { WIN_FONS = 0, WIN_SCRUB = 1 };

    Resampler_table     *_next;
    unsigned int         _refc;
    float               *_ctab;
    double               _fr;
    unsigned int         _hl;
    unsigned int         _np;
    unsigned int         _win;

    static Resampler_table *create (double fr, unsigned int hl, unsigned int np);
    static void destroy (Resampler_table *T);

    static Resampler_table  *_list;
    static Resampler_mutex   _mutex;
};


#endif
