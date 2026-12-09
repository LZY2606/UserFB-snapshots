/*
 * Stand-alone soil column driver for the VIC finite-difference soil thermal
 * solver (frozen soil; IMPLICIT / EXP_TRANS / NOFLUX taken from the case).
 *
 * The surface node temperature is prescribed from a seasonal + diurnal
 * forcing; each step calls the same solver sequence that
 * func_surf_energy_bal() uses, then refreshes node ice / conductivity /
 * heat capacity with distribute_node_moisture_properties().
 *
 * usage: frost_column <case-file>
 *
 * case file: "key value" lines
 *   implicit exp_trans noflux tfallback  (VIC global options, default 0 1 0 1)
 *   nnodes  dp  dt_hours  days  start_doy  tmean  tamp  tdiur  tbot
 *   nlayer  depth1 depth2 depth3   sat1 sat2 sat3
 *   bulk_density soil_density quartz organic expt bubble
 *   report_every (steps)
 */
#include <vic_run.h>

option_struct     options;
parameters_struct param;
global_param_struct global_param;
size_t            NR;
size_t            NF;
FILE             *LOG_DEST;

void initialize_options(void);
void initialize_parameters(void);

static double
getkv(FILE *f, const char *key, double dflt)
{
    char   k[64];
    double v;
    rewind(f);
    while (fscanf(f, "%63s %lf", k, &v) == 2) {
        if (strcmp(k, key) == 0) {
            return v;
        }
    }
    return dflt;
}

int
main(int argc, char **argv)
{
    FILE    *f;
    int      Nnodes, Nlayer, nsteps, step, k, l, report_every;
    double   dp, dt_h, days, doy0, tmean, tamp, tdiur, tbot, Bexp;
    double   depth[MAX_LAYERS], moist[MAX_LAYERS], porosity[MAX_LAYERS];
    double   expt[MAX_LAYERS], bubble[MAX_LAYERS], quartz[MAX_LAYERS];
    double   organic[MAX_LAYERS], bulk_density[MAX_LAYERS];
    double   soil_density[MAX_LAYERS], bulk_dens_min[MAX_LAYERS];
    double   soil_dens_min[MAX_LAYERS];
    double   Zsum[MAX_NODES], alpha[MAX_NODES], beta[MAX_NODES];
    double   gamma[MAX_NODES], por_node[MAX_NODES], expt_node[MAX_NODES];
    double   bub_node[MAX_NODES], moist_node[MAX_NODES], ice_node[MAX_NODES];
    double   kappa_node[MAX_NODES], Cs_node[MAX_NODES];
    double   T[MAX_NODES], Tnew[MAX_NODES];
    char     fbflag[MAX_NODES];
    unsigned fbcount[MAX_NODES];
    int      FIRST_SOLN[2];
    int      Error;
    long     n_fallback = 0, n_tfb = 0;
    double   deltat, hours, Tsurf;

    if (argc < 2 || (f = fopen(argv[1], "r")) == NULL) {
        fprintf(stderr, "usage: %s <case-file>\n", argv[0]);
        return 2;
    }
    LOG_DEST = stderr;
    initialize_options();
    initialize_parameters();
    options.FROZEN_SOIL = true;
    options.QUICK_FLUX = false;

    Nnodes = (int) getkv(f, "nnodes", 18);
    dp = getkv(f, "dp", 4.0);
    dt_h = getkv(f, "dt_hours", 3);
    days = getkv(f, "days", 120);
    doy0 = getkv(f, "start_doy", 280);
    tmean = getkv(f, "tmean", -1.0);
    tamp = getkv(f, "tamp", 14.0);
    tdiur = getkv(f, "tdiur", 5.0);
    tbot = getkv(f, "tbot", 1.5);
    Nlayer = (int) getkv(f, "nlayer", 3);
    options.IMPLICIT = getkv(f, "implicit", 0) != 0;
    options.EXP_TRANS = getkv(f, "exp_trans", 1) != 0;
    options.NOFLUX = getkv(f, "noflux", 0) != 0;
    options.TFALLBACK = getkv(f, "tfallback", 1) != 0;
    report_every = (int) getkv(f, "report_every", 8);
    options.Nnode = Nnodes;
    options.Nlayer = Nlayer;
    if (Nnodes < 4 || Nnodes > MAX_NODES || Nlayer < 1 || Nlayer > 3) {
        fprintf(stderr, "bad nnodes/nlayer\n");
        return 2;
    }
    for (l = 0; l < Nlayer; l++) {
        char key[32];
        double sat;
        snprintf(key, sizeof key, "depth%d", l + 1);
        depth[l] = getkv(f, key, l == 0 ? 0.1 : (l == 1 ? 0.4 : 1.0));
        snprintf(key, sizeof key, "sat%d", l + 1);
        sat = getkv(f, key, 0.8);
        bulk_density[l] = getkv(f, "bulk_density", 1450.);
        soil_density[l] = getkv(f, "soil_density", 2685.);
        bulk_dens_min[l] = bulk_density[l];
        soil_dens_min[l] = soil_density[l];
        quartz[l] = getkv(f, "quartz", 0.45);
        organic[l] = getkv(f, "organic", 0.0);
        expt[l] = getkv(f, "expt", 11.0);
        bubble[l] = getkv(f, "bubble", 25.0);
        porosity[l] = 1.0 - bulk_density[l] / soil_density[l];
        moist[l] = sat * porosity[l] * depth[l] * MM_PER_M;
    }
    fclose(f);

    if (options.EXP_TRANS) {
        Bexp = logf(dp + 1.) / (double) (Nnodes - 1);
        for (k = 0; k < Nnodes; k++) {
            Zsum[k] = expf(Bexp * k) - 1.;
        }
    }
    else {
        /* same node layout as read_soilparam() for EXP_TRANS = FALSE */
        double dz[MAX_NODES], z;
        dz[0] = dz[1] = dz[2] = depth[0];
        Zsum[0] = 0;
        Zsum[1] = depth[0];
        z = 2. * depth[0];
        Zsum[2] = z;
        for (k = 3; k < Nnodes - 1; k++) {
            dz[k] = (dp - depth[0] * 2.5) / ((double) Nnodes - 3.5);
            z += (dz[k] + dz[k - 1]) / 2.;
            Zsum[k] = z;
        }
        dz[Nnodes - 1] = (dp - z - dz[Nnodes - 2] / 2.) * 2.;
        z += (dz[Nnodes - 2] + dz[Nnodes - 1]) / 2.;
        Zsum[Nnodes - 1] = z;
    }
    set_node_parameters(Zsum, por_node, expt_node, bub_node, alpha, beta,
                        gamma, depth, porosity, expt, bubble, Nnodes, Nlayer);

    for (k = 0; k < Nnodes; k++) {
        T[k] = tbot + (tmean + tamp * cos(2 * M_PI * (doy0 - 200) / 365.) -
                       tbot) * exp(-Zsum[k] / 1.5);
    }
    distribute_node_moisture_properties(moist_node, ice_node, kappa_node,
                                        Cs_node, Zsum, T, por_node, expt_node,
                                        bub_node, moist, depth, soil_dens_min,
                                        bulk_dens_min, quartz, soil_density,
                                        bulk_density, organic, Nnodes, Nlayer,
                                        true);

    deltat = dt_h * SEC_PER_HOUR;
    nsteps = (int) (days * 24. / dt_h + 0.5);
    for (step = 0; step < nsteps; step++) {
        hours = (step + 1) * dt_h;
        Tsurf = tmean +
                tamp * cos(2 * M_PI * (doy0 + hours / 24. - 200.) / 365.) +
                tdiur * sin(2 * M_PI * (hours / 24. - 0.375));
        T[0] = Tsurf;
        if (!options.NOFLUX) {
            T[Nnodes - 1] = tbot;
        }
        for (k = 0; k < Nnodes; k++) {
            Tnew[k] = T[k];
        }
        for (k = 0; k < Nnodes; k++) {
            fbflag[k] = 0;
            fbcount[k] = 0;
        }
        FIRST_SOLN[0] = true;
        FIRST_SOLN[1] = true;
        Error = 0;
        if (options.IMPLICIT) {
            Error = solve_T_profile_implicit(Tnew, T, fbflag, fbcount, Zsum,
                                         kappa_node, Cs_node, moist_node,
                                         deltat, por_node, bub_node, expt_node,
                                         ice_node, alpha, beta, gamma, dp,
                                         Nnodes, FIRST_SOLN, options.NOFLUX,
                                         options.EXP_TRANS, bulk_dens_min,
                                         soil_dens_min, quartz, bulk_density,
                                         soil_density, organic, depth);
        }
        if (!options.IMPLICIT || Error == 1) {
            if (options.IMPLICIT) {
                n_fallback++;
            }
            FIRST_SOLN[0] = true;
            Error = solve_T_profile(Tnew, T, fbflag, fbcount, Zsum,
                                    kappa_node, Cs_node, moist_node, deltat,
                                    por_node, bub_node, expt_node, ice_node,
                                    alpha, beta, gamma, dp, Nnodes,
                                    FIRST_SOLN, true, options.NOFLUX,
                                    options.EXP_TRANS);
        }
        if (Error == ERROR) {
            fprintf(stderr, "solver error at step %d\n", step);
            return 1;
        }
        for (k = 0; k < Nnodes; k++) {
            n_tfb += fbcount[k];
            T[k] = Tnew[k];
        }
        distribute_node_moisture_properties(moist_node, ice_node, kappa_node,
                                            Cs_node, Zsum, T, por_node,
                                            expt_node, bub_node, moist, depth,
                                            soil_dens_min, bulk_dens_min,
                                            quartz, soil_density, bulk_density,
                                            organic, Nnodes, Nlayer, true);
        if ((step + 1) % report_every == 0) {
            printf("t=%8.1fh", hours);
            for (k = 0; k < Nnodes; k++) {
                printf(" %.5f", T[k]);
            }
            printf("\n");
        }
    }
    printf("steps %d fallback %ld tfallback %ld\n", nsteps, n_fallback, n_tfb);
    return 0;
}
