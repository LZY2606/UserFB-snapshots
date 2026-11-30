/**
 *
 * "A Collection of Useful C++ Classes for Digital Signal Processing"
 * By Vinnie Falco and Bernd Porr
 *
 * Official project location:
 * https://github.com/berndporr/iir1
 *
 * See Documentation.txt for contact information, notes, and bibliography.
 * 
 * -----------------------------------------------------------------
 *
 * License: MIT License (http://www.opensource.org/licenses/mit-license.php)
 * Copyright (c) 2009 by Vinnie Falco
 * Copyright (c) 2011 by Bernd Porr
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 **/

#pragma once

#include "Biquad.h"
#include "Cascade.h"
#include "StageMigration.h"
#include "State.h"

#include <type_traits>

namespace Iir
{

/**
 * Single pole, Biquad and cascade of Biquads with parameters allowing
 * for directly setting the parameters.
 **/

namespace Custom
{

/**
 * Outcome of a between-block section reordering with state migration.
 * The delay values are indexed by the new section position; each pair
 * holds the two real recursion states of transposed Direct Form II.
 **/
template <std::size_t NSOS>
struct MigrationResult
{
    /** True when the constraints admitted a finite solution and the
     *  new order plus delay lines have been committed. **/
    bool success = false;

    /** Effective numerical rank of the zero-input response
     *  constraints.  It can be smaller than 2*NSOS when sections
     *  share observable modes. **/
    int rank = 0;

    /** Norm of the residual of the accepted minimum-norm solution. **/
    double residualNorm = 0.0;

    /** Delay lines committed to the live cascade, new order. **/
    std::array<std::array<double, 2>, NSOS> delays{};
};


/**
 * Setting up a filter with with one real pole, real zero and scale it by the scale factor
 * \param scale Scale the FIR coefficients by this factor
 * \param pole Position of the pole on the real axis
 * \param zero Position of the zero on the real axis
 **/
struct OnePole : public Biquad
{
    void setup (double scale, double pole, double zero);
};

/**
 * Set a pole/zero pair in polar coordinates and scale the FIR filter coefficients
 * \param poleRho Radius of the pole
 * \param poleTheta Angle of the pole
 * \param zeroRho Radius of the zero
 * \param zeroTheta Angle of the zero
 **/
struct TwoPole : public Biquad
{
    void setup (double scale, double poleRho, double poleTheta, double zeroRho,
                double zeroTheta);
};

/**
 * A custom cascade of 2nd order (SOS / biquads) filters.
 * \param NSOS The number of 2nd order filters / biquads.
 * \param StateType The filter topology: DirectFormI, DirectFormII, ...
 **/
template <std::size_t NSOS, class StateType = DEFAULT_STATE>
struct SOSCascade : CascadeStages<NSOS, StateType>
{
    /**
	 * Default constructor which creates a unity gain filter of NSOS biquads.
	 * Set the filter coefficients later with the setup() method.
	 **/
    SOSCascade () = default;

    /**
     * Python scipy.signal-friendly setting of coefficients.
	 * Initialises the coefficients of the whole chain of
	 * biquads / SOS. The argument is a 2D array where the 1st
     * dimension holds an array of 2nd order biquad / SOS coefficients.
     * The six SOS coefficients are ordered "Python" style with first
     * the FIR coefficients (B) and then the IIR coefficients (A).
     * The 2D const double array needs to have exactly the size [NSOS][6].
	 * \param sosCoefficients 2D array Python style sos[NSOS][6]. Indexing: 0-2: FIR-, 3-5: IIR-coefficients.
	 **/
    SOSCascade (const double (&sosCoefficients)[NSOS][6])
    {
        CascadeStages<NSOS, StateType>::setup (sosCoefficients);
    }

    /**
     * Python scipy.signal-friendly setting of coefficients.
	 * Initialises the coefficients of the whole chain of
	 * biquads / SOS. The argument is a 2D array where the 1st
     * dimension holds an array of 2nd order biquad / SOS coefficients.
     * The six SOS coefficients are ordered "Python" style with first
     * the FIR coefficients (B) and then the IIR coefficients (A).
     * The 2D const double array needs to have exactly the size [NSOS][6].
	 * \param sosCoefficients 2D array Python style sos[NSOS][6]. Indexing: 0-2: FIR-, 3-5: IIR-coefficients.
	 **/
    SOSCascade (const std::array<std::array<double, 6>, NSOS> sosCoefficients)
    {
        CascadeStages<NSOS, StateType>::setup (sosCoefficients);
    }

    /**
     * Python scipy.signal-friendly setting of coefficients.
	 * Sets the coefficients of the whole chain of
	 * biquads / SOS. The argument is a 2D array where the 1st
     * dimension holds an array of 2nd order biquad / SOS coefficients.
     * The six SOS coefficients are ordered "Python" style with first
     * the FIR coefficients (B) and then the IIR coefficients (A).
     * The 2D const double array needs to have exactly the size [NSOS][6].
	 * \param sosCoefficients 2D array Python style sos[NSOS][6]. Indexing: 0-2: FIR-, 3-5: IIR-coefficients.
	 **/
    void setup (const double (&sosCoefficients)[NSOS][6])
    {
        CascadeStages<NSOS, StateType>::setup (sosCoefficients);
    }

	/**
     * Python scipy.signal-friendly setting of coefficients.
	 * Sets the coefficients of the whole chain of
	 * biquads / SOS. The argument is a 2D array where the 1st
     * dimension holds an array of 2nd order biquad / SOS coefficients.
     * The six SOS coefficients are ordered "Python" style with first
     * the FIR coefficients (B) and then the IIR coefficients (A).
     * The 2D const double array needs to have exactly the size [NSOS][6].
	 * \param sosCoefficients 2D array Python style sos[NSOS][6]. Indexing: 0-2: FIR-, 3-5: IIR-coefficients.
	 **/
    void setup (const std::array<std::array<double, 6>, NSOS> sosCoefficients)
    {
        CascadeStages<NSOS, StateType>::setup (sosCoefficients);
    }

    static_assert (NSOS >= 1, "SOSCascade needs at least one section.");

    /**
     * Reorders the SOS sections between two processing blocks without
     * resetting the delay lines.  Only transposed Direct Form II
     * cascades of 1 to 6 sections provide this entry point; the other
     * state topologies keep their original setup/filter/reset behaviour.
     *
     * \p newOrder must be a complete permutation of the current
     * section indices: position i of the new order receives the
     * normalised coefficient set of section newOrder[i] untouched.
     * The delay lines are relocated by solving the zero-input
     * response constraints for the minimum 2-norm vector of the two
     * real recursion states of every section, so that any identical
     * non-zero input continuing after the boundary produces the same
     * output as the cascade would have produced in the old order.
     *
     * No past input samples are required and no samples are patched
     * in: after a successful call the ordinary filter() route runs
     * with the migrated delay lines.
     *
     * On failure no coefficient or state of the running cascade is
     * modified and the existing filter remains usable.
     *
     * \param newOrder Permutation of [0, NSOS); newOrder[i] is the
     *                 old index of the section moved to position i.
     **/
    template <class U = StateType, std::size_t N = NSOS,
              class = std::enable_if_t<
                  std::is_same<U, TransposedDirectFormII>::value
                  && (N >= 1) && (N <= 6)>>
    MigrationResult<NSOS> migrateState (const std::array<int, NSOS>& newOrder)
    {
        MigrationResult<NSOS> result;

        // Validate the permutation before touching any live data.
        std::array<bool, NSOS> seen{};
        for (std::size_t i = 0; i < NSOS; ++i)
        {
            const int idx = newOrder[i];
            if (idx < 0 || idx >= static_cast<int> (NSOS) || seen[idx])
                return result;
            seen[idx] = true;
        }

        // Control-side copies of the running cascade.  The processing
        // object keeps serving audio until a finite solution commits.
        std::array<Biquad, NSOS> oldStages;
        std::array<std::array<double, 2>, NSOS> oldStates{};
        for (std::size_t i = 0; i < NSOS; ++i)
        {
            oldStages[i] = this->stageAt (static_cast<int> (i));
            const TransposedDirectFormII& state =
                this->stateAt (static_cast<int> (i));
            oldStates[i][0] = state.getState1 ();
            oldStates[i][1] = state.getState2 ();
            if (!std::isfinite (oldStates[i][0])
                || !std::isfinite (oldStates[i][1]))
                return result;
        }

        const Migration::Tdf2MigrationOutcome<NSOS> solved =
            Migration::computeTdf2Migration (oldStages, oldStates, newOrder);
        if (!solved.success)
            return result;

        // Commit atomically: first move the normalised coefficient
        // sets, then install the relocated delay lines.
        std::array<Biquad, NSOS> committedStages;
        for (std::size_t i = 0; i < NSOS; ++i)
            committedStages[i] = oldStages[static_cast<std::size_t> (newOrder[i])];
        for (std::size_t i = 0; i < NSOS; ++i)
            this->stageAt (static_cast<int> (i)) = committedStages[i];
        for (std::size_t i = 0; i < NSOS; ++i)
        {
            this->stateAt (static_cast<int> (i)).setState (
                solved.delays[i][0], solved.delays[i][1]);
        }

        result.success = true;
        result.rank = solved.rank;
        result.residualNorm = solved.residualNorm;
        result.delays = solved.delays;
        return result;
    }
};

}

}
