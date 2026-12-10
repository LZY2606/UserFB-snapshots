/**
 * integrator_ias15.h: The high order IAS15 integrator.
 * 
 * Copyright (c) 2015 Hanno Rein
 *
 * This file is part of rebound.
 *
 * rebound is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * rebound is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with rebound.  If not, see <http://www.gnu.org/licenses/>.
 *
 */
#ifndef _INTEGRATOR_IAS15_H
#define _INTEGRATOR_IAS15_H

extern const struct reb_integrator reb_integrator_ias15;

struct reb_integrator_ias15_state {
    double epsilon;                 // Precision control parameter
    double min_dt;                  // Minimal timestep
#define REB_IAS15_ADAPTIVEMODE(X,Y) \
    X(Y, 0, INDIVIDUAL)     /* fractional error is calculated separately for each particle              */ \
    X(Y, 1, GLOBAL)         /* fractional error is calculated globally (was default until 01/2024)      */ \
    X(Y, 2, PRS23)          /* Pham, Rein & Spiegel (2023) timestep criterion (default since 01/2024)   */ \
    X(Y, 3, AARSETH85)       /* Aarseth (1985) timestep criterion                                        */
    enum {
        REB_GENERATE_ENUM(REB_IAS15_ADAPTIVEMODE)
    } adaptive_mode;                    // Determines how the timestep is chosen
    uint64_t iterations_max_exceeded;   // Counter how many times the iteration did not converge. 
    size_t N_allocated;          
    double* REB_RESTRICT at;
    double* REB_RESTRICT x0;
    double* REB_RESTRICT v0;
    double* REB_RESTRICT a0;
    double* REB_RESTRICT csx;
    double* REB_RESTRICT csv;
    double* REB_RESTRICT csa0;
    // The following are reb_dp7 pointers. See implementation for details.
    double* REB_RESTRICT g;
    double* REB_RESTRICT b;
    double* REB_RESTRICT csb;             // Compensated summation storage for b
    double* REB_RESTRICT e;
    double* REB_RESTRICT br;              // Used for resetting the b coefficients if a timestep gets rejected
    double* REB_RESTRICT er;              // Same for e coefficients
    // Dense output (internal use only). Stores the polynomial representation of
    // the last successful timestep so that the state can be evaluated at any
    // time inside that timestep without additional force evaluations.
    double* REB_RESTRICT dopt_x0;         // Positions at the beginning of the last step
    double* REB_RESTRICT dopt_v0;         // Velocities at the beginning of the last step
    double* REB_RESTRICT dopt_a0;         // Accelerations at the beginning of the last step
    double* REB_RESTRICT dopt_b;          // Converged b coefficients of the last step (7*N3)
    double* REB_RESTRICT dopt_end_x;      // Exact positions at the end of the last step
    double* REB_RESTRICT dopt_end_v;      // Exact velocities at the end of the last step
    double* REB_RESTRICT dopt_sample_x;   // Interpolated positions currently in the particle array
    double* REB_RESTRICT dopt_sample_v;   // Interpolated velocities currently in the particle array
    double dopt_t0;                       // Time at the beginning of the last step
    double dopt_t_end;                    // Time at the end of the last step
    double dopt_dt;                       // Timestep of the last step
    double dopt_returned_t;               // Time stored in the particle array at the last return (may be interpolated)
    size_t dopt_N;                        // Number of real particles for which the dense output is valid
    size_t dopt_N_var;                    // Number of variational particles for which the dense output is valid
    const size_t* dopt_map;               // Particle map for which the dense output is valid
    const struct reb_particle* dopt_particles; // Particle array for which the dense output is valid
    int dopt_valid;                       // 1 if the dense output fields are valid
    int dopt_sampled;                     // 1 if the particle array currently holds an interpolated state
    int dopt_track;                       // 1 if dense output snapshots should be recorded
};

// Dense output helpers (internal use only, implemented in integrator_ias15.c).
// Returns 1 if the current simulation can use IAS15 dense output for sampling.
int reb_integrator_ias15_dense_eligible(struct reb_simulation* r);
// Enables/disables recording of dense output snapshots during timesteps.
void reb_integrator_ias15_dense_set_track(struct reb_simulation* r, int on);
// If the particle array currently holds an interpolated sample (and was not
// modified by the user), restores the exact end-of-step state. Returns 1 if
// the exact state was restored, 0 otherwise.
int reb_integrator_ias15_dense_restore(struct reb_simulation* r);
// Prepares the particle state for an integration towards tmax. Returns 1 if the
// request was already satisfied (state and time are set) and no stepping is
// needed, 0 if the caller should step normally.
int reb_integrator_ias15_dense_prepare(struct reb_simulation* r, double tmax);
// Called after a timestep. If tmax lies within the last successful step, the
// state is interpolated and 1 is returned. Otherwise 0 is returned.
int reb_integrator_ias15_dense_try_interpolate(struct reb_simulation* r, double tmax);
// Invalidates any stored dense output.
void reb_integrator_ias15_dense_invalidate(struct reb_simulation* r);

// Returns the gravitational timescale as calculated in Pham, Rein, Spiegel (2023). Useful for setting the initial IAS15 timestep.
REB_API double reb_integrator_ias15_timescale(struct reb_simulation* r);

#endif
