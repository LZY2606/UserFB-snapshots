/**
 * Sampling an eccentric planetary system at a fixed cadence
 *
 * This example integrates the same planetary system twice with IAS15:
 * once straight to the final time, and once while stopping at
 * a regular cadence to record the state (as one would do to build
 * a radial velocity curve or a list of transit times).
 * For both runs it prints the number of timesteps, the number of
 * force evaluations and the relative energy error.
 *
 * Usage: ./rebound [number of samples] [final time]
 */
#include "rebound.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static long force_evaluations = 0;

static void count_force_evaluations(struct reb_simulation* const r){
    (void)r;
    force_evaluations++;
}

static struct reb_simulation* setup(void){
    struct reb_simulation* r = reb_simulation_create();
    r->G = 1;
    reb_simulation_set_integrator(r, "ias15");
    r->additional_forces = count_force_evaluations;
    reb_simulation_add_fmt(r, "m", 1.0);
    reb_simulation_add_fmt(r, "m a e", 1e-6, 1.0, 0.9);
    reb_simulation_add_fmt(r, "m a e inc omega", 1e-3, 5.2, 0.05, 0.05, 1.3);
    reb_simulation_move_to_com(r);
    return r;
}

static void run(int samples, double tmax){
    struct reb_simulation* r = setup();
    double E0 = reb_simulation_energy(r);
    force_evaluations = 0;
    for (int i=1; i<=samples; i++){
        reb_simulation_integrate(r, tmax*(double)i/(double)samples);
        // A real application would record r->particles here.
    }
    double E1 = reb_simulation_energy(r);
    printf("samples=%-6d t=%.3f steps=%-8llu force_evaluations=%-9ld evaluations_per_step=%.2f dE/E=%.2e\n",
            samples, r->t, (unsigned long long)r->steps_done, force_evaluations,
            (double)force_evaluations/(double)r->steps_done, fabs((E1-E0)/E0));
    reb_simulation_free(r);
}

int main(int argc, char* argv[]){
    int samples = argc>1 ? atoi(argv[1]) : 20000;
    double tmax = argc>2 ? atof(argv[2]) : 2000.;
    run(1, tmax);
    run(samples, tmax);
    return 0;
}
