/******************************************************************************
 * @section DESCRIPTION
 *
 * This subroutine redistributes soil properties based on the thermal solutions
 * found for the current time step.
 *****************************************************************************/

#include <vic_run.h>

/******************************************************************************
 * @brief    This subroutine redistributes soil properties based on the thermal
 *           solutions found for the current time step.
 *****************************************************************************/
int
calc_layer_average_thermal_props(energy_bal_struct *energy,
                                 layer_data_struct *layer,
                                 soil_con_struct   *soil_con,
                                 size_t             Nnodes,
                                 double            *T)
{
    extern option_struct options;

    size_t               i;
    int                  ErrorFlag;
    size_t               tmpTshape[] = {
        options.Nlayer, Nnodes,
        options.Nfrost + 1
    };
    size_t               tmpZshape[] = {
        options.Nlayer, Nnodes
    };
    double            ***tmpT;
    double             **tmpZ;

    // allocate memory for tmpT and tmpZ
    malloc_3d_double(tmpTshape, &tmpT);
    malloc_2d_double(tmpZshape, &tmpZ);

    if (options.FROZEN_SOIL && soil_con->FS_ACTIVE) {
        find_0_degree_fronts(energy, soil_con->Zsum_node, T, Nnodes);
    }
    else {
        energy->Nfrost = 0;
    }

    /** Store Layer Temperature Values **/
    for (i = 0; i < Nnodes; i++) {
        energy->T[i] = T[i];
    }

    if (energy->Nfrost > 0) {
        energy->frozen = true;
    }
    else {
        energy->frozen = false;
    }

    /** Compute Soil Layer average  properties **/
    if (options.QUICK_FLUX) {
        ErrorFlag = estimate_layer_temperature_quick_flux(layer,
                                                          soil_con->depth,
                                                          soil_con->dp,
                                                          energy->T[0],
                                                          energy->T[1],
                                                          soil_con->avg_temp);
        if (ErrorFlag == ERROR) {
            return (ERROR);
        }
        ErrorFlag = estimate_layer_ice_content_quick_flux(layer,
                                                          soil_con->depth,
                                                          soil_con->max_moist,
                                                          soil_con->expt,
                                                          soil_con->bubble,
                                                          soil_con->frost_fract,
                                                          soil_con->frost_slope,
                                                          soil_con->FS_ACTIVE);
        if (ErrorFlag == ERROR) {
            return (ERROR);
        }
    }
    else {
        estimate_frost_temperature_and_depth(tmpT,
                                             tmpZ,
                                             soil_con->Zsum_node,
                                             energy->T,
                                             soil_con->depth,
                                             soil_con->frost_fract,
                                             soil_con->frost_slope,
                                             Nnodes,
                                             options.Nlayer);
        ErrorFlag = estimate_layer_temperature(layer,
                                               tmpT,
                                               tmpZ,
                                               soil_con->Zsum_node,
                                               soil_con->depth,
                                               Nnodes,
                                               options.Nlayer);
        if (ErrorFlag == ERROR) {
            return (ERROR);
        }
        ErrorFlag = estimate_layer_ice_content(layer,
                                               tmpT,
                                               tmpZ,
                                               soil_con->Zsum_node,
                                               soil_con->depth,
                                               soil_con->max_moist,
                                               soil_con->expt,
                                               soil_con->bubble,
                                               Nnodes,
                                               options.Nlayer,
                                               soil_con->FS_ACTIVE);
        if (ErrorFlag == ERROR) {
            return (ERROR);
        }
    }

    // free memory for tmpT and tmpZ
    free_3d_double(tmpTshape, tmpT);
    free_2d_double(tmpZshape, tmpZ);

    return (0);
}

/******************************************************************************
 * @brief    Iteratively solve the soil temperature profile using a numerical
 *           difference equation.  The solution equation is second order in
 *           space, and first order in time.
 *****************************************************************************/
int
solve_T_profile(double   *T,
                double   *T0,
                char     *Tfbflag,
                unsigned *Tfbcount,
                double   *Zsum,
                double   *kappa,
                double   *Cs,
                double   *moist,
                double    deltat,
                double   *max_moist,
                double   *bubble,
                double   *expt,
                double   *ice,
                double   *alpha,
                double   *beta,
                double   *gamma,
                double    Dp,
                int       Nnodes,
                int      *FIRST_SOLN,
                int       FS_ACTIVE,
                int       NOFLUX,
                int       EXP_TRANS)
{
    double *aa, *bb, *cc, *dd, *ee, Bexp;
    int     Error;
    int     j;

    // TODO: remove use of static variables (see GH #735), for now:
    // make static variables thread safe
    static double A[MAX_NODES];
    static double B[MAX_NODES];
    static double C[MAX_NODES];
    static double D[MAX_NODES];
    static double E[MAX_NODES];
    #pragma omp threadprivate(A, B, C, D, E)

    if (FIRST_SOLN[0]) {
        if (EXP_TRANS) {
            Bexp = logf(Dp + 1.) / (double) (Nnodes - 1);
        }

        FIRST_SOLN[0] = false;
        if (!EXP_TRANS) {
            for (j = 1; j < Nnodes - 1; j++) {
                A[j] = Cs[j] * alpha[j - 1] * alpha[j - 1];
                B[j] = (kappa[j + 1] - kappa[j - 1]) * deltat;
                C[j] = 2 * deltat * kappa[j] * alpha[j - 1] / gamma[j - 1];
                D[j] = 2 * deltat * kappa[j] * alpha[j - 1] / beta[j - 1];
                E[j] = CONST_RHOICE * CONST_LATICE *
                       alpha[j - 1] * alpha[j - 1];
            }
            if (NOFLUX) {
                j = Nnodes - 1;
                A[j] = Cs[j] * alpha[j - 1] * alpha[j - 1];
                B[j] = (kappa[j] - kappa[j - 1]) * deltat;
                C[j] = 2 * deltat * kappa[j] * alpha[j - 1] / gamma[j - 1];
                D[j] = 2 * deltat * kappa[j] * alpha[j - 1] / beta[j - 1];
                E[j] = CONST_RHOICE * CONST_LATICE *
                       alpha[j - 1] * alpha[j - 1];
            }
        }
        else { // grid transformation terms
            for (j = 1; j < Nnodes - 1; j++) {
                A[j] = 4 * Bexp * Bexp * Cs[j] * (Zsum[j] + 1) * (Zsum[j] + 1);
                B[j] = (kappa[j + 1] - kappa[j - 1]) * deltat;
                C[j] = 4 * deltat * kappa[j];
                D[j] = 2 * deltat * kappa[j] * Bexp;
                E[j] = 4 * Bexp * Bexp * CONST_RHOICE * CONST_LATICE *
                       (Zsum[j] + 1) * (Zsum[j] + 1);
            }
            if (NOFLUX) {
                j = Nnodes - 1;
                A[j] = 4 * Bexp * Bexp * Cs[j] * (Zsum[j] + 1) * (Zsum[j] + 1);
                B[j] = (kappa[j] - kappa[j - 1]) * deltat;
                C[j] = 4 * deltat * kappa[j];
                D[j] = 2 * deltat * kappa[j] * Bexp;
                E[j] = 4 * Bexp * Bexp * CONST_RHOICE * CONST_LATICE *
                       (Zsum[j] + 1) * (Zsum[j] + 1);
            }
        }
    }

    aa = &A[0];
    bb = &B[0];
    cc = &C[0];
    dd = &D[0];
    ee = &E[0];

    for (j = 0; j < Nnodes; j++) {
        T[j] = T0[j];
    }

    Error = calc_soil_thermal_fluxes(Nnodes, T, T0, Tfbflag, Tfbcount, moist,
                                     max_moist, ice, bubble, expt, gamma, aa,
                                     bb, cc, dd, ee, FS_ACTIVE, NOFLUX,
                                     EXP_TRANS);

    return (Error);
}

/******************************************************************************
 * @brief    Iteratively solve the soil temperature profile using a numerical
 *           difference equation.  The solution equation is second order in
 *           space, and first order in time.
 *****************************************************************************/
int
solve_T_profile_implicit(double   *T,                               // update
                         double   *T0,                        // keep
                         char     *Tfbflag,
                         unsigned *Tfbcount,
                         double   *Zsum,                      // soil parameter
                         double   *kappa,                     // update if necessary
                         double   *Cs,                        // update if necessary
                         double   *moist,                     // keep
                         double    deltat,                    // model parameter
                         double   *max_moist,                 // soil parameter
                         double   *bubble,                    // soil parameter
                         double   *expt,                      // soil parameter
                         double   *ice,                       // update if necessary
                         double   *alpha,                     // soil parameter
                         double   *beta,                      // soil parameter
                         double   *gamma,                     // soil parameter
                         double    Dp,                        // soil parameter
                         int       Nnodes,                   // model parameter
                         int      *FIRST_SOLN,               // update
                         int       NOFLUX,
                         int       EXP_TRANS,
                         double   *bulk_dens_min,              // soil parameter
                         double   *soil_dens_min,              // soil parameter
                         double   *quartz,                    // soil parameter
                         double   *bulk_density,              // soil parameter
                         double   *soil_density,              // soil parameter
                         double   *organic,                    // soil parameter
                         double   *depth)                     // soil parameter
{
    extern option_struct options;
    int                  n, Error;
    double               res[MAX_NODES];
    void                 (*vecfunc)(double *, double *, int, int, ...);
    int                  j;

    if (FIRST_SOLN[0]) {
        FIRST_SOLN[0] = false;
    }

    // initialize fda_heat_eqn:
    // pass model parameters, initial states, and soil parameters
    // it MUST be initialized before Newton-Raphson searching
    if (!NOFLUX) {
        n = Nnodes - 2;
    }
    else {
        n = Nnodes - 1;
    }

    fda_heat_eqn(&T[1], res, n, 1, deltat, NOFLUX, EXP_TRANS, T0,
                 moist, ice, kappa, Cs, max_moist, bubble, expt,
                 alpha, beta, gamma, Zsum, Dp, bulk_dens_min, soil_dens_min,
                 quartz, bulk_density, soil_density, organic, depth,
                 options.Nlayer);

    // modified Newton-Raphson to solve for new T
    vecfunc = &(fda_heat_eqn);
    Error = newt_raph(vecfunc, &T[1], n);

    // update temperature boundaries
    if (Error == 0) {
        T[0] = T0[0]; // surface
        if (!NOFLUX) {
            T[Nnodes - 1] = T0[Nnodes - 1]; // bottom boundary
        }
        if (options.TFALLBACK) {
            // HACK to prevent runaway cold nose
            // Handle the case in which the a node was colder than both the nodes above and below
            // in the last time step, and that both differences have increased between the last
            // time step and the current one.
            for (j = 1; j < Nnodes - 1; j++) {
                if ((T0[j - 1] - T0[j] > 0 && T0[j + 1] - T0[j] > 0 &&
                     (T[j - 1] - T[j]) - (T0[j - 1] - T0[j]) > 0 &&
                     (T[j + 1] - T[j]) - (T0[j + 1] - T0[j]) > 0) ||
                    (T0[j - 1] - T0[j] < 0 && T0[j + 1] - T0[j] < 0 &&
                     (T[j - 1] - T[j]) - (T0[j - 1] - T0[j]) < 0 &&
                     (T[j + 1] - T[j]) - (T0[j + 1] - T0[j]) < 0)) {
                    T[j] = 0.5 * (T[j - 1] + T[j + 1]); // crude fix for now; just average the T's without taking distance, conductivities into account
                    Tfbflag[j] = 1;
                    Tfbcount[j]++;
                }
            }
        }
    }

    return (Error);
}


/******************************************************************************
 * @section DESCRIPTION
 *
 * Fast tight solver for the classic IMPLICIT == FALSE soil thermal system.
 *
 * The historical Gauss-Seidel relaxation in calc_soil_thermal_fluxes()
 * stops on a fixed 1.e-2 C one-sweep node-change criterion.  With 40-50
 * thermal nodes and 3-24 h steps the smooth-mode convergence factor of
 * that relaxation is very close to one (especially on the stretched
 * EXP_TRANS grid), so the loose stop leaves front nodes up to ~1 C away
 * from the fully converged root; tightening the stop costs several times
 * the runtime because every frozen node additionally runs a Brent solve.
 *
 * The solver below converges the SAME discrete equations -- the residual
 * expression of soil_thermal_eqn(), the fixed A..E coefficients built by
 * solve_T_profile(), the phase-change unfrozen-water curve and the
 * node-1 cold-nose modification -- with a damped Newton-Raphson iteration
 * and an analytic tridiagonal Jacobian (each node equation only couples
 * the node and its two neighbours).  The original Gauss-Seidel/Brent
 * relaxation is retained verbatim as thermal_gs_relax() and used as a
 * robustness fallback.  No discretization term, coefficient or flag
 * semantics is changed.
 *****************************************************************************/

/* Convergence controls for the banded Newton solve.  The temperature
 * tolerance is far below the 0.01 C acceptance target so that the
 * remaining iteration error is negligible compared with reference
 * uncertainty. */
#define THERM_NEWTON_MAXITER  40
#define THERM_NEWTON_TOL_X    1.0e-11
#define THERM_NEWTON_MAXLS    20

/******************************************************************************
 * @brief Residual (and analytic derivatives) of one soil thermal node eqn.
 *
 * Mirrors the expression evaluated by soil_thermal_eqn() for the discrete
 * equation used by the IMPLICIT FALSE path.  @p phase_active selects the
 * frozen/nonlinear branch (phase curve plus cold-nose modification) vs the
 * unfrozen linear branch (new ice forced to zero, no cold-nose term),
 * matching the branch choice in the original Gauss-Seidel loop.
 *
 * Derivatives are returned for the branch active at the evaluation point:
 *   d_self : derivative w.r.t. the candidate node temperature T
 *   d_TL   : derivative w.r.t. the deeper neighbour TL (T[j+1], or the
 *            node itself for the NOFLUX bottom row)
 *   d_TU   : derivative w.r.t. the shallower neighbour TU (T[j-1])
 *****************************************************************************/
static double
thermal_node_residual(int    node,
                      double T,
                      double TL,
                      double TU,
                      double T0,
                      double moist,
                      double max_moist,
                      double bubble,
                      double expt,
                      double ice0,
                      double A,
                      double B,
                      double C,
                      double D,
                      double E,
                      int    EXP_TRANS,
                      int    phase_active,
                      double *d_self,
                      double *d_TL,
                      double *d_TU)
{
    double ice_new;
    double dice_dT = 0.0;
    double flux_term1;
    double flux_term2;
    double value;
    int    cold_nose = 0;

    if (phase_active && T < 0.) {
        /* same phase curve and clipping as soil_thermal_eqn() */
        double uf = maximum_unfrozen_water(T, max_moist, bubble, expt);
        ice_new = moist - uf;
        if (ice_new < 0.) {
            ice_new = 0.;
        }
        if (ice_new > max_moist) {
            ice_new = max_moist;
        }
        if (ice_new > 0. && ice_new < max_moist) {
            /* Unclamped power-law branch.  With
             *   uf = max_moist * base^p,  p = -2/(expt-3),
             *   base = K*(-T),
             * one gets d(uf)/dT = p*uf/T and d(ice)/dT = -d(uf)/dT. */
            double p = -(2.0 / (expt - 3.0));
            dice_dT = -(p * uf / T);
        }
    }
    else {
        /* unfrozen branch: the discrete equation takes ice_new = 0 */
        ice_new = 0.;
    }

    if (!EXP_TRANS) {
        /* value = -A*(T-T0) + B*(TL-TU) + C*(TL-T) - D*(T-TU)
         *         + E*(ice-ice0) */
        value = -A * (T - T0) + B * (TL - TU) + C * (TL - T) -
                D * (T - TU) + E * (ice_new - ice0);
        *d_self = -A - C - D + E * dice_dT;
        *d_TL = B + C;
        *d_TU = -B + D;

        flux_term1 = B * (TL - TU);
        flux_term2 = C * (TL - T) - D * (T - TU);
    }
    else {
        /* grid-transformed form:
         * value = -A*(T-T0) + B*(TL-TU) + C*(TL-2T+TU)
         *         - D*(TL-TU) + E*(ice-ice0) */
        value = -A * (T - T0) + B * (TL - TU) +
                C * (TL - 2. * T + TU) - D * (TL - TU) +
                E * (ice_new - ice0);
        *d_self = -A - 2. * C + E * dice_dT;
        *d_TL = B + C - D;
        *d_TU = -B + C + D;

        flux_term1 = B * (TL - TU);
        flux_term2 = C * (TL - 2. * T + TU) - D * (TL - TU);
    }

    /* Preserve the near-surface "cold nose" treatment exactly as in
     * soil_thermal_eqn() (node index 1 only).  When the pathology test
     * fires, flux_term1 = B*(TL-TU) is dropped from the equation. */
    if (node == 1 && fabs(TL - TU) > 5. && (T < TL && T < TU)) {
        if ((flux_term1 < 0 && flux_term2 > 0) &&
            fabs(flux_term1) > fabs(flux_term2)) {
            cold_nose = 1;
        }
    }
    if (cold_nose) {
        if (!EXP_TRANS) {
            value = -A * (T - T0) + C * (TL - T) - D * (T - TU) +
                    E * (ice_new - ice0);
            *d_self = -A - C - D + E * dice_dT;
            *d_TL = C;
            *d_TU = D;
        }
        else {
            value = -A * (T - T0) + C * (TL - 2. * T + TU) -
                    D * (TL - TU) + E * (ice_new - ice0);
            *d_self = -A - 2. * C + E * dice_dT;
            *d_TL = C - D;
            *d_TU = C + D;
        }
    }

    return (value);
}

/******************************************************************************
 * @brief Thomas algorithm for a tridiagonal system J dx = rhs.
 *
 * lo[i] = J[i][i-1] (lo[0] unused), di[i] = J[i][i],
 * up[i] = J[i][i+1] (up[n-1] unused).  The solution is returned in rhs.
 * Returns 1 if a zero pivot is encountered.
 *****************************************************************************/
static int
thermal_tridiag_solve(double *lo,
                      double *di,
                      double *up,
                      double *rhs,
                      int     n)
{
    double cp[MAX_NODES];
    double rp[MAX_NODES];
    double denom;
    int    i;
    int    j;

    if (n <= 0 || fabs(di[0]) < 1.0e-300) {
        return (1);
    }
    cp[0] = up[0] / di[0];
    rp[0] = rhs[0] / di[0];
    for (i = 1; i < n; i++) {
        denom = di[i] - lo[i] * cp[i - 1];
        if (fabs(denom) < 1.0e-300) {
            return (1);
        }
        cp[i] = up[i] / denom;
        rp[i] = (rhs[i] - lo[i] * rp[i - 1]) / denom;
    }
    rhs[n - 1] = rp[n - 1];
    for (j = n - 2; j >= 0; j--) {
        rhs[j] = rp[j] - cp[j] * rhs[j + 1];
    }
    return (0);
}

/******************************************************************************
 * @brief Evaluate one Newton row for local unknown index i.
 *
 * The unknown vector x[] holds T[ilo..ihi]; Tbound[] is the full T array
 * whose fixed boundary slots (surface T[0], and the bottom T[Nnodes-1]
 * when NOFLUX is false) supply the neighbour values outside the unknown
 * range.  The NOFLUX bottom row uses the node's own temperature as TL,
 * matching the fixed point of the original bottom-node update.
 *****************************************************************************/
static double
thermal_newton_row(int          i,
                   const double *x,
                   const double *Tbound,
                   int           ilo,
                   int           ihi,
                   int           Nnodes,
                   int           NOFLUX,
                   const double *T0,
                   const double *moist,
                   const double *max_moist,
                   const double *bubble,
                   const double *expt,
                   const double *ice,
                   const double *A,
                   const double *B,
                   const double *C,
                   const double *D,
                   const double *E,
                   int           EXP_TRANS,
                   int           frozen_active,
                   double       *d_self,
                   double       *d_TL,
                   double       *d_TU)
{
    int    j = ilo + i;
    double Tj = x[i];
    double TU;
    double TL;
    int    phase_active;

    if (j - 1 >= ilo) {
        TU = x[i - 1];
    }
    else {
        TU = Tbound[j - 1];
    }

    if (NOFLUX && j == Nnodes - 1) {
        TL = Tj;
    }
    else if (j + 1 <= ihi) {
        TL = x[i + 1];
    }
    else {
        TL = Tbound[j + 1];
    }

    /* same branch rule as the original sweep: frozen phase equation only
     * while the node iterate is below freezing and frozen soil is active */
    phase_active = frozen_active && (Tj < 0.);

    return (thermal_node_residual(j, Tj, TL, TU, T0[j], moist[j],
                                 max_moist[j], bubble[j], expt[j], ice[j],
                                 A[j], B[j], C[j], D[j], E[j], EXP_TRANS,
                                 phase_active, d_self, d_TL, d_TU));
}

/******************************************************************************
 * @brief Assemble the residual vector and tridiagonal Jacobian for the
 *        unknown vector xv[] (local indices covering T[ilo..ihi]).
 *        Returns the residual 2-norm, or -1 if a non-finite value appears.
 *****************************************************************************/
static double
thermal_newton_assemble(const double *xv,
                        double       *R,
                        double       *lo,
                        double       *di,
                        double       *up,
                        const double *Tbound,
                        int           ilo,
                        int           ihi,
                        int           Nnodes,
                        int           NOFLUX,
                        const double *T0,
                        const double *moist,
                        const double *max_moist,
                        const double *bubble,
                        const double *expt,
                        const double *ice,
                        const double *A,
                        const double *B,
                        const double *C,
                        const double *D,
                        const double *E,
                        int           EXP_TRANS,
                        int           frozen_active,
                        int           m)
{
    double rnorm = 0.;
    int    i;

    for (i = 0; i < m; i++) {
        int    j = ilo + i;
        double d_self;
        double d_TL;
        double d_TU;

        R[i] = thermal_newton_row(i, xv, Tbound, ilo, ihi, Nnodes, NOFLUX,
                                   T0, moist, max_moist, bubble, expt, ice,
                                   A, B, C, D, E, EXP_TRANS, frozen_active,
                                   &d_self, &d_TL, &d_TU);
        if (!isfinite(R[i])) {
            return (-1.0);
        }
        rnorm += R[i] * R[i];

        /* assemble the tridiagonal Jacobian */
        di[i] = d_self;
        lo[i] = 0.;
        up[i] = 0.;
        if (NOFLUX && j == Nnodes - 1) {
            /* TL aliases the node's own unknown */
            di[i] += d_TL;
        }
        else if (j + 1 <= ihi) {
            up[i] = d_TL;
        }
        if (j - 1 >= ilo) {
            lo[i] = d_TU;
        }
    }
    return (sqrt(rnorm));
}

/******************************************************************************
 * @brief Solve the coupled soil temperature system with damped Newton.
 *
 * On entry T[] holds the incoming profile (equal to T0[] at the call from
 * solve_T_profile()).  On success the converged interior temperatures are
 * written back to T[1..ihi] and 0 is returned; on any failure 1 is
 * returned so the caller can run the original relaxation fallback.
 *
 * The residual/Jacobian evaluation at an accepted line-search trial is
 * cached and reused as the next iteration's linearization, so each Newton
 * step needs only one full row evaluation pass.
 *****************************************************************************/
static int
thermal_newton_solve(double        *T,
                     double        *T0,
                     double        *moist,
                     double        *max_moist,
                     double        *bubble,
                     double        *expt,
                     double        *ice,
                     double        *A,
                     double        *B,
                     double        *C,
                     double        *D,
                     double        *E,
                     int            Nnodes,
                     int            FS_ACTIVE,
                     int            NOFLUX,
                     int            EXP_TRANS)
{
    extern option_struct options;

    int    ilo = 1;
    int    ihi = NOFLUX ? Nnodes - 1 : Nnodes - 2;
    int    m = ihi - ilo + 1;
    double x[MAX_NODES];
    double xt[MAX_NODES];
    double R[MAX_NODES];
    double Rt[MAX_NODES];
    double lo[MAX_NODES];
    double di[MAX_NODES];
    double up[MAX_NODES];
    double tlo[MAX_NODES];
    double tdi[MAX_NODES];
    double tup[MAX_NODES];
    double dx[MAX_NODES];
    int    frozen_active = FS_ACTIVE && options.FROZEN_SOIL;
    int    it;
    int    i;
    int    ls;
    double rnorm;
    double tnorm;
    double lambda;
    double maxdx;

    if (m < 1 || m > MAX_NODES) {
        return (1);
    }
    for (i = 0; i < m; i++) {
        x[i] = T[ilo + i];
    }

    rnorm = thermal_newton_assemble(x, R, lo, di, up, T, ilo, ihi, Nnodes,
                                    NOFLUX, T0, moist, max_moist, bubble, expt,
                                    ice, A, B, C, D, E, EXP_TRANS,
                                    frozen_active, m);
    if (rnorm < 0.) {
        return (1);
    }

    for (it = 0; it < THERM_NEWTON_MAXITER; it++) {
        for (i = 0; i < m; i++) {
            dx[i] = -R[i];
        }
        if (thermal_tridiag_solve(lo, di, up, dx, m) != 0) {
            return (1);
        }
        for (i = 0; i < m; i++) {
            if (!isfinite(dx[i])) {
                return (1);
            }
        }

        maxdx = 0.;
        for (i = 0; i < m; i++) {
            if (fabs(dx[i]) > maxdx) {
                maxdx = fabs(dx[i]);
            }
        }
        if (maxdx <= THERM_NEWTON_TOL_X) {
            for (i = 0; i < m; i++) {
                T[ilo + i] = x[i];
            }
            return (0);
        }

        /* backtracking line search on the residual 2-norm.  Build the
         * whole trial vector first so neighbour lookups in the row
         * residuals see a consistent trial state.  The accepted trial's
         * residual and Jacobian are cached for the next iteration. */
        lambda = 1.0;
        for (ls = 0; ls < THERM_NEWTON_MAXLS; ls++) {
            int ok = 1;

            for (i = 0; i < m; i++) {
                xt[i] = x[i] + lambda * dx[i];
                if (!isfinite(xt[i])) {
                    ok = 0;
                    break;
                }
            }
            if (ok) {
                tnorm = thermal_newton_assemble(xt, Rt, tlo, tdi, tup, T,
                                                ilo, ihi, Nnodes, NOFLUX, T0,
                                                moist, max_moist, bubble, expt,
                                                ice, A, B, C, D, E, EXP_TRANS,
                                                frozen_active, m);
                if (tnorm < 0.) {
                    ok = 0;
                }
            }
            if (ok &&
                (tnorm <= rnorm * (1.0 - 1.0e-4 * lambda) ||
                 tnorm < 1.0e-300)) {
                for (i = 0; i < m; i++) {
                    x[i] = xt[i];
                    R[i] = Rt[i];
                    lo[i] = tlo[i];
                    di[i] = tdi[i];
                    up[i] = tup[i];
                }
                rnorm = tnorm;
                break;
            }
            lambda *= 0.5;
        }
        if (ls == THERM_NEWTON_MAXLS) {
            return (1);
        }
    }

    /* iteration cap reached without a tight Newton correction */
    return (1);
}

/******************************************************************************
 * @brief TFALLBACK cold-nose post-processing (unchanged semantics).
 *
 * Applies the same growing-local-extremum test as the tail of the original
 * Gauss-Seidel routine and replaces the offending node by the unweighted
 * mean of its neighbours, recording the fallback flag/count.  Loop order
 * and in-place updates are preserved exactly.
 *****************************************************************************/
static void
thermal_cold_nose_postcheck(double          *T,
                            const double    *Tlast,
                            char            *Tfbflag,
                            unsigned int    *Tfbcount,
                            int              Nnodes)
{
    int j;

    for (j = 1; j < Nnodes - 1; j++) {
        if ((Tlast[j - 1] - Tlast[j] > 0 &&
             Tlast[j + 1] - Tlast[j] > 0 &&
             (T[j - 1] - T[j]) - (Tlast[j - 1] - Tlast[j]) > 0 &&
             (T[j + 1] - T[j]) - (Tlast[j + 1] - Tlast[j]) > 0) ||
            (Tlast[j - 1] - Tlast[j] < 0 &&
             Tlast[j + 1] - Tlast[j] < 0 &&
             (T[j - 1] - T[j]) - (Tlast[j - 1] - Tlast[j]) < 0 &&
             (T[j + 1] - T[j]) - (Tlast[j + 1] - Tlast[j]) < 0)) {
            T[j] = 0.5 * (T[j - 1] + T[j + 1]);
            Tfbflag[j] = 1;
            Tfbcount[j]++;
        }
    }
}

/******************************************************************************
 * @brief    Original Gauss-Seidel/Brent soil thermal relaxation,
 *           retained verbatim as the robustness fallback for
 *           calc_soil_thermal_fluxes().  The convergence stop and
 *           iteration cap are supplied by the caller.
 *****************************************************************************/
static int
thermal_gs_relax(int       Nnodes,
                         double   *T,
                         double   *T0,
                         char     *Tfbflag,
                         unsigned *Tfbcount,
                         double   *moist,
                         double   *max_moist,
                         double   *ice,
                         double   *bubble,
                         double   *expt,
                         double   *gamma,
                         double   *A,
                         double   *B,
                         double   *C,
                         double   *D,
                         double   *E,
                         int       FS_ACTIVE,
                         int       NOFLUX,
                         int       EXP_TRANS,
                         double    conv_threshold,
                         int       max_iter)
{
    extern option_struct     options;
    extern parameters_struct param;

    int                      Error;
    char                     Done;
    int                      j;
    int                      ItCount;
    double                   threshold = conv_threshold; /* temperature profile iteration threshold */
    double                   maxdiff;
    double                   diff;
    double                   oldT;
    double                   Tlast[MAX_NODES];

    Error = 0;
    Done = false;
    ItCount = 0;

    /* initialize Tlast */
    for (j = 0; j < Nnodes; j++) {
        Tlast[j] = T[j];
    }

    /* initialize Tfbflag, Tfbcount */
    for (j = 0; j < Nnodes; j++) {
        Tfbflag[j] = 0;
        Tfbcount[j] = 0;
    }

    while (!Done && Error == 0 && ItCount < max_iter) {
        ItCount++;
        maxdiff = threshold;
        for (j = 1; j < Nnodes - 1; j++) {
            oldT = T[j];

            /**	2nd order variable kappa equation **/

            if (T[j] >= 0 || !FS_ACTIVE || !options.FROZEN_SOIL) {
                if (!EXP_TRANS) {
                    T[j] = (A[j] * T0[j] +
                            B[j] * (T[j + 1] - T[j - 1]) +
                            C[j] * T[j + 1] +
                            D[j] * T[j - 1] +
                            E[j] * (0. - ice[j])) / (A[j] + C[j] + D[j]);
                }
                else {
                    T[j] = (A[j] * T0[j] +
                            B[j] * (T[j + 1] - T[j - 1]) +
                            C[j] * (T[j + 1] + T[j - 1]) -
                            D[j] * (T[j + 1] - T[j - 1]) +
                            E[j] * (0. - ice[j])) / (A[j] + 2. * C[j]);
                }
            }
            else {
                T[j] =
                    root_brent(T0[j] - (param.SOIL_DT), T0[j] + (param.SOIL_DT),
                               soil_thermal_eqn,
                               T[j + 1], T[j - 1], T0[j], moist[j],
                               max_moist[j], bubble[j], expt[j], ice[j],
                               A[j], B[j], C[j], D[j], E[j], EXP_TRANS, j);
                if (T[j] <= -998) {
                    if (options.TFALLBACK) {
                        T[j] = T0[j];
                        Tfbflag[j] = 1;
                        Tfbcount[j]++;
                    }
                    else {
                        error_solve_T_profile(T[j], T[j + 1], T[j - 1], T0[j],
                                              moist[j],
                                              max_moist[j], bubble[j], expt[j],
                                              ice[j],
                                              gamma[j - 1], A[j], B[j], C[j],
                                              D[j],
                                              E[j]);
                        return (ERROR);
                    }
                }
            }

            diff = fabs(oldT - T[j]);
            if (diff > maxdiff) {
                maxdiff = diff;
            }
        }

        if (NOFLUX) {
            /** Solve for bottom temperature if using no flux lower boundary **/
            j = Nnodes - 1;
            oldT = T[j];

            if (T[j] >= 0 || !FS_ACTIVE || !options.FROZEN_SOIL) {
                if (!EXP_TRANS) {
                    T[j] =
                        (A[j] * T0[j] + B[j] * (T[j] - T[j - 1]) +
                         C[j] * T[j] + D[j] * T[j - 1] +
                         E[j] * (0. - ice[j])) / (A[j] + C[j] + D[j]);
                }
                else {
                    T[j] = (A[j] * T0[j] +
                            B[j] * (T[j] - T[j - 1]) +
                            C[j] * (T[j] + T[j - 1]) -
                            D[j] * (T[j] - T[j - 1]) +
                            E[j] * (0. - ice[j])) / (A[j] + 2. * C[j]);
                }
            }
            else {
                T[Nnodes - 1] = root_brent(T0[Nnodes - 1] - param.SOIL_DT,
                                           T0[Nnodes - 1] + param.SOIL_DT,
                                           soil_thermal_eqn,
                                           T[Nnodes - 1],
                                           T[Nnodes - 2], T0[Nnodes - 1],
                                           moist[Nnodes - 1],
                                           max_moist[Nnodes - 1],
                                           bubble[j], expt[Nnodes - 1],
                                           ice[Nnodes - 1],
                                           A[j], B[j], C[j], D[j], E[j],
                                           EXP_TRANS, j);
                if (T[j] <= -998) {
                    if (options.TFALLBACK) {
                        T[j] = T0[j];
                        Tfbflag[j] = 1;
                        Tfbcount[j]++;
                    }
                    else {
                        error_solve_T_profile(T[Nnodes - 1], T[Nnodes - 1],
                                              T[Nnodes - 2], T0[Nnodes - 1],
                                              moist[Nnodes - 1],
                                              max_moist[Nnodes - 1],
                                              bubble[Nnodes - 1],
                                              expt[Nnodes - 1], ice[Nnodes - 1],
                                              gamma[Nnodes - 2],
                                              A[j], B[j], C[j], D[j], E[j]);
                        return (ERROR);
                    }
                }
            }

            diff = fabs(oldT - T[Nnodes - 1]);
            if (diff > maxdiff) {
                maxdiff = diff;
            }
        }

        if (maxdiff <= threshold) {
            Done = true;
        }
    }

    if (options.TFALLBACK) {
        // HACK to prevent runaway cold nose
        // Handle the case in which the a node was colder than both the nodes above and below
        // in the last time step, and that both differences have increased between the last
        // time step and the current one.
        for (j = 1; j < Nnodes - 1; j++) {
            if ((Tlast[j - 1] - Tlast[j] > 0 && Tlast[j + 1] - Tlast[j] > 0 &&
                 (T[j - 1] - T[j]) - (Tlast[j - 1] - Tlast[j]) > 0 &&
                 (T[j + 1] - T[j]) - (Tlast[j + 1] - Tlast[j]) > 0) ||
                (Tlast[j - 1] - Tlast[j] < 0 && Tlast[j + 1] - Tlast[j] < 0 &&
                 (T[j - 1] - T[j]) - (Tlast[j - 1] - Tlast[j]) < 0 &&
                 (T[j + 1] - T[j]) - (Tlast[j + 1] - Tlast[j]) < 0)) {
                T[j] = 0.5 * (T[j - 1] + T[j + 1]); // crude fix for now; just average the T's without taking distance, conductivities into account
                Tfbflag[j] = 1;
                Tfbcount[j]++;
            }
        }
    }

    if (!Done && !Error) {
        if (options.TFALLBACK) {
            for (j = 0; j < Nnodes; j++) {
                T[j] = T0[j];
                Tfbflag[j] = 1;
                Tfbcount[j]++;
            }
        }
        else {
            fprintf(LOG_DEST,
                    "ERROR: Temperature Profile Unable to Converge!!!\n");
            fprintf(LOG_DEST, "Dumping Profile Temperatures (last, new).\n");
            for (j = 0; j < Nnodes; j++) {
                fprintf(LOG_DEST, "%f\t%f\n", T0[j], T[j]);
            }
            log_err("Cannot solve temperature profile:\n"
                    "\tToo Many Iterations in solve_T_profile");
            return (ERROR);
        }
    }

    return (Error);
}

/******************************************************************************
 * @brief    Calculate soil thermal fluxes
 *
 * Entry point for the classic IMPLICIT == FALSE soil temperature solve
 * (called by solve_T_profile()).  The discrete equations and all of their
 * coefficients are unchanged; the tight banded Newton solver
 * (thermal_newton_solve) converges them directly to a level far below the
 * 0.01 C reporting tolerance.  If that solve cannot converge robustly, the
 * original Gauss-Seidel/Brent relaxation (thermal_gs_relax) is run with a
 * tight stopping criterion.  The TFALLBACK cold-nose post-processing keeps
 * its original semantics for both paths.
 *****************************************************************************/
int
calc_soil_thermal_fluxes(int       Nnodes,
                         double   *T,
                         double   *T0,
                         char     *Tfbflag,
                         unsigned *Tfbcount,
                         double   *moist,
                         double   *max_moist,
                         /* Parameter order matches the original definition
                          * and the call from solve_T_profile(): the ice
                          * content array arrives before the bubble/exponent
                          * soil-curve parameters. */
                         double   *ice,
                         double   *bubble,
                         double   *expt,
                         double   *gamma,
                         double   *A,
                         double   *B,
                         double   *C,
                         double   *D,
                         double   *E,
                         int       FS_ACTIVE,
                         int       NOFLUX,
                         int       EXP_TRANS)
{
    extern option_struct options;

    double Tlast[MAX_NODES];
    int    j;
    int    Error;

    /* T arrives as a copy of T0 (see solve_T_profile()); keep that profile
     * for the TFALLBACK growing-extremum test and reset the fallback
     * counters exactly as the original routine did. */
    for (j = 0; j < Nnodes; j++) {
        Tlast[j] = T[j];
        Tfbflag[j] = 0;
        Tfbcount[j] = 0;
    }

    /* The banded Newton solver uses the conventional
     * (max_moist, bubble, expt, ice) ordering. */
    if (thermal_newton_solve(T, T0, moist, max_moist, bubble, expt, ice,
                             A, B, C, D, E, Nnodes, FS_ACTIVE, NOFLUX,
                             EXP_TRANS) == 0) {
        if (options.TFALLBACK) {
            thermal_cold_nose_postcheck(T, Tlast, Tfbflag, Tfbcount,
                                        Nnodes);
        }
        return (0);
    }

    /* Newton did not converge robustly for this step: restore the incoming
     * profile and use the original Gauss-Seidel/Brent relaxation with a
     * tight stop.  thermal_gs_relax() keeps the original parameter order
     * and performs its own Tlast/flag initialization and TFALLBACK
     * handling. */
    for (j = 0; j < Nnodes; j++) {
        T[j] = T0[j];
    }
    Error = thermal_gs_relax(Nnodes, T, T0, Tfbflag, Tfbcount, moist,
                             max_moist, ice, bubble, expt, gamma, A, B, C,
                             D, E, FS_ACTIVE, NOFLUX, EXP_TRANS,
                             1.0e-10, 20000);

    return (Error);
}

/******************************************************************************
 * @brief    Dummy function to allow calling of error_print_solve_T_profile()
 *****************************************************************************/
double
error_solve_T_profile(double Tj,
                      ...)
{
    va_list ap;

    double  error;

    va_start(ap, Tj);
    error = error_print_solve_T_profile(Tj, ap);
    va_end(ap);

    return error;
}

/******************************************************************************
 * @brief    Print soil temperature terms.
 *****************************************************************************/
double
error_print_solve_T_profile(double  T,
                            va_list ap)
{
    double TL;
    double TU;
    double T0;
    double moist;
    double max_moist;
    double bubble;
    double expt;
    double ice0;
    double gamma;
    double A;
    double B;
    double C;
    double D;
    double E;

    TL = (double) va_arg(ap, double);
    TU = (double) va_arg(ap, double);
    T0 = (double) va_arg(ap, double);
    moist = (double) va_arg(ap, double);
    max_moist = (double) va_arg(ap, double);
    bubble = (double) va_arg(ap, double);
    expt = (double) va_arg(ap, double);
    ice0 = (double) va_arg(ap, double);
    gamma = (double) va_arg(ap, double);
    A = (double) va_arg(ap, double);
    B = (double) va_arg(ap, double);
    C = (double) va_arg(ap, double);
    D = (double) va_arg(ap, double);
    E = (double) va_arg(ap, double);

    log_warn("solve_T_profile failed to converge to a solution "
             "in root_brent.  Variable values will be dumped to the "
             "screen, check for invalid values.");

    fprintf(LOG_DEST, "T\t%f\n", T);
    fprintf(LOG_DEST, "TL\t%f\n", TL);
    fprintf(LOG_DEST, "TU\t%f\n", TU);
    fprintf(LOG_DEST, "T0\t%f\n", T0);
    fprintf(LOG_DEST, "moist\t%f\n", moist);
    fprintf(LOG_DEST, "max_moist\t%f\n", max_moist);
    fprintf(LOG_DEST, "bubble\t%f\n", bubble);
    fprintf(LOG_DEST, "expt\t%f\n", expt);
    fprintf(LOG_DEST, "ice0\t%f\n", ice0);
    fprintf(LOG_DEST, "gamma\t%f\n", gamma);
    fprintf(LOG_DEST, "A\t%f\n", A);
    fprintf(LOG_DEST, "B\t%f\n", B);
    fprintf(LOG_DEST, "C\t%f\n", C);
    fprintf(LOG_DEST, "D\t%f\n", D);
    fprintf(LOG_DEST, "E\t%f\n", E);

    log_warn("Finished dumping values for solve_T_profile.\n"
             "Try increasing SOIL_DT to get model to complete cell.\n"
             "Then check output for instabilities.");

    return(ERROR);
}

/******************************************************************************
 * @brief    Heat Equation for implicit scheme (used to calculate residual of
 *           the heat equation) passed from solve_T_profile_implicit
 *****************************************************************************/
void
fda_heat_eqn(double T_2[],
             double res[],
             int    n,
             int    init,
             ...)
{
    char    PAST_BOTTOM;
    double  storage_term, flux_term, phase_term, flux_term1, flux_term2;
    double  Lsum;
    int     i;
    size_t  lidx;
    int     focus, left, right;

    // argument list handling
    va_list arg_addr;

    // TODO: remove use of static variables (see GH #735), for now:
    // make static variables thread safe
    static double  deltat;
    static int     NOFLUX;
    static int     EXP_TRANS;
    static double *T0;
    static double *moist;
    static double *ice;
    static double *kappa;
    static double *Cs;
    static double *max_moist;
    static double *bubble;
    static double *expt;
    static double *alpha;
    static double *beta;
    static double *gamma;
    static double *Zsum;
    static double  Dp;
    static double *bulk_dens_min;
    static double *soil_dens_min;
    static double *quartz;
    static double *bulk_density;
    static double *soil_density;
    static double *organic;
    static double *depth;
    static size_t  Nlayers;

    // variables used to calculate residual of the heat equation
    // defined here
    static double Ts;
    static double Tb;

    // locally used variables
    static double ice_new[MAX_NODES], Cs_new[MAX_NODES], kappa_new[MAX_NODES];
    static double DT[MAX_NODES], DT_down[MAX_NODES], DT_up[MAX_NODES];
    static double Dkappa[MAX_NODES];
    static double Bexp;

    #pragma omp threadprivate(deltat, NOFLUX, EXP_TRANS, T0, moist, ice, \
    kappa, Cs, max_moist, bubble, expt, alpha, beta, gamma, Zsum, Dp, \
    bulk_dens_min, soil_dens_min, quartz, bulk_density, soil_density, organic, \
    depth, Nlayers, Ts, Tb, ice_new, Cs_new, kappa_new, DT, DT_down, DT_up, \
    Dkappa, Bexp)

    // initialize variables if init==1
    if (init == 1) {
        va_start(arg_addr, init);
        deltat = va_arg(arg_addr, double);
        NOFLUX = va_arg(arg_addr, int);
        EXP_TRANS = va_arg(arg_addr, int);
        T0 = va_arg(arg_addr, double *);
        moist = va_arg(arg_addr, double *);
        ice = va_arg(arg_addr, double *);
        kappa = va_arg(arg_addr, double *);
        Cs = va_arg(arg_addr, double *);
        max_moist = va_arg(arg_addr, double *);
        bubble = va_arg(arg_addr, double *);
        expt = va_arg(arg_addr, double *);
        alpha = va_arg(arg_addr, double *);
        beta = va_arg(arg_addr, double *);
        gamma = va_arg(arg_addr, double *);
        Zsum = va_arg(arg_addr, double *);
        Dp = va_arg(arg_addr, double);
        bulk_dens_min = va_arg(arg_addr, double *);
        soil_dens_min = va_arg(arg_addr, double *);
        quartz = va_arg(arg_addr, double *);
        bulk_density = va_arg(arg_addr, double *);
        soil_density = va_arg(arg_addr, double *);
        organic = va_arg(arg_addr, double *);
        depth = va_arg(arg_addr, double *);
        Nlayers = va_arg(arg_addr, size_t);

        if (EXP_TRANS) {
            if (!NOFLUX) {
                Bexp = logf(Dp + 1.) / (double)(n + 1);
            }
            else {
                Bexp = logf(Dp + 1.) / (double)(n);
            }
        }

        Ts = T0[0];
        if (!NOFLUX) {
            Tb = T0[n + 1];
        }
        else {
            Tb = T0[n];
        }
        for (i = 0; i < n; i++) {
            T_2[i] = T0[i + 1];
        }
    }
    // calculate residuals if init==0
    else {
        // get the range of columns to calculate
        va_start(arg_addr, init);
        focus = va_arg(arg_addr, int);

        // calculate all entries if focus == -1
        if (focus == -1) {
            lidx = 0;
            Lsum = 0.;
            PAST_BOTTOM = false;

            for (i = 0; i < n + 1; i++) {
                kappa_new[i] = kappa[i];
                if (i >= 1) { // all but surface node
                    // update ice contents
                    if (T_2[i - 1] < 0) {
                        ice_new[i] = moist[i] - maximum_unfrozen_water(
                            T_2[i - 1],
                            max_moist[
                                i], bubble[i], expt[i]);
                        if (ice_new[i] < 0) {
                            ice_new[i] = 0;
                        }
                    }
                    else {
                        ice_new[i] = 0;
                    }
                    Cs_new[i] = Cs[i];

                    // update other states due to ice content change
                    /***********************************************/
                    if (ice_new[i] != ice[i]) {
                        kappa_new[i] = soil_conductivity(moist[i],
                                                         moist[i] - ice_new[i],
                                                         soil_dens_min[lidx],
                                                         bulk_dens_min[lidx],
                                                         quartz[lidx],
                                                         soil_density[lidx],
                                                         bulk_density[lidx],
                                                         organic[lidx]);
                        Cs_new[i] = volumetric_heat_capacity(
                            bulk_density[lidx] / soil_density[lidx],
                            moist[i] - ice_new[i], ice_new[i], organic[lidx]);
                    }
                    /************************************************/
                }

                if (Zsum[i] > Lsum + depth[lidx] && !PAST_BOTTOM) {
                    Lsum += depth[lidx];
                    lidx++;
                    if (lidx == Nlayers) {
                        PAST_BOTTOM = true;
                        lidx = Nlayers - 1;
                    }
                }
            }

            // constants used in fda equation
            for (i = 0; i < n; i++) {
                if (i == 0) {
                    DT[i] = T_2[i + 1] - Ts;
                    DT_up[i] = T_2[i] - Ts;
                    DT_down[i] = T_2[i + 1] - T_2[i];
                }
                else if (i == n - 1) {
                    DT[i] = Tb - T_2[i - 1];
                    DT_up[i] = T_2[i] - T_2[i - 1];
                    DT_down[i] = Tb - T_2[i];
                }
                else {
                    DT[i] = T_2[i + 1] - T_2[i - 1];
                    DT_up[i] = T_2[i] - T_2[i - 1];
                    DT_down[i] = T_2[i + 1] - T_2[i];
                }
                if (i < n - 1) {
                    Dkappa[i] = kappa_new[i + 2] - kappa_new[i];
                }
                else if (!NOFLUX) {
                    Dkappa[i] = kappa_new[i + 2] - kappa_new[i];
                }
                else {
                    Dkappa[i] = kappa_new[i + 1] - kappa_new[i];
                }
            }

            for (i = 0; i < n; i++) {
                storage_term =
                    Cs_new[i +
                           1] *
                    (T_2[i] -
                     T0[i +
                        1]) / deltat + T_2[i] *
                    (Cs_new[i + 1] - Cs[i + 1]) / deltat;
                if (!EXP_TRANS) {
                    flux_term1 = Dkappa[i] / alpha[i] * DT[i] / alpha[i];
                    flux_term2 =
                        kappa_new[i +
                                  1] *
                        (DT_down[i] / gamma[i] - DT_up[i] /
                         beta[i]) / (0.5 * alpha[i]);
                }
                else { // grid transformation
                    flux_term1 = Dkappa[i] / 2. * DT[i] / 2. /
                                 (Bexp *
                                  (Zsum[i +
                                        1] + 1.)) / (Bexp * (Zsum[i + 1] + 1.));
                    flux_term2 =
                        kappa_new[i +
                                  1] *
                        ((DT_down[i] -
                          DT_up[i]) /
                         (Bexp *
                          (Zsum[i +
                                1] +
                           1.)) /
                         (Bexp *
                          (Zsum[i +
                                1] +
                           1.)) - DT[i] / 2. /
                         (Bexp * (Zsum[i + 1] + 1.) * (Zsum[i + 1] + 1.)));
                }
                // inelegant fix for "cold nose" problem - when a very cold node skates off to
                // much colder and breaks the second law of thermodynamics (because
                // flux_term1 exceeds flux_term2 in absolute magnitude) - therefore, don't let
                // that node get any colder.  This only seems to happen in the first and
                // second near-surface nodes.
                flux_term = flux_term1 + flux_term2;
                phase_term = CONST_RHOICE * CONST_LATICE *
                             (ice_new[i + 1] - ice[i + 1]) / deltat;
                res[i] = flux_term + phase_term - storage_term;
            }
        }
        // only calculate entries focus-1, focus, and focus+1 if focus has a value>=0
        else {
            if (focus == 0) {
                left = 0;
            }
            else {
                left = focus - 1;
            }
            if (focus == n - 1) {
                right = n - 1;
            }
            else {
                right = focus + 1;
            }

            // update ice content for node focus and its adjacents
            for (i = left; i <= right; i++) {
                if (T_2[i] < 0) {
                    ice_new[i + 1] = moist[i + 1] - maximum_unfrozen_water(
                        T_2[i],
                        max_moist[
                            i + 1], bubble[i + 1], expt[i + 1]);
                    if (ice_new[i + 1] < 0) {
                        ice_new[i + 1] = 0;
                    }
                }
                else {
                    ice_new[i + 1] = 0;
                }
            }

            // update other parameters due to ice content change
            /********************************************************/
            lidx = 0;
            Lsum = 0.;
            PAST_BOTTOM = false;
            for (i = 0; i <= right + 1; i++) {
                if (i >= left + 1) {
                    if (ice_new[i] != ice[i]) {
                        kappa_new[i] = soil_conductivity(moist[i],
                                                         moist[i] - ice_new[i],
                                                         soil_dens_min[lidx],
                                                         bulk_dens_min[lidx],
                                                         quartz[lidx],
                                                         soil_density[lidx],
                                                         bulk_density[lidx],
                                                         organic[lidx]);
                        Cs_new[i] = volumetric_heat_capacity(
                            bulk_density[lidx] / soil_density[lidx],
                            moist[i] - ice_new[i], ice_new[i], organic[lidx]);
                    }
                }
                if (Zsum[i] > Lsum + depth[lidx] && !PAST_BOTTOM) {
                    Lsum += depth[lidx];
                    lidx++;
                    if (lidx == Nlayers) {
                        PAST_BOTTOM = true;
                        lidx = Nlayers - 1;
                    }
                }
            }
            /*********************************************************/

            // update other states due to ice content change
            for (i = left; i <= right; i++) {
                if (i == 0) {
                    DT[i] = T_2[i + 1] - Ts;
                    DT_up[i] = T_2[i] - Ts;
                    DT_down[i] = T_2[i + 1] - T_2[i];
                }
                else if (i == n - 1) {
                    DT[i] = Tb - T_2[i - 1];
                    DT_up[i] = T_2[i] - T_2[i - 1];
                    DT_down[i] = Tb - T_2[i];
                }
                else {
                    DT[i] = T_2[i + 1] - T_2[i - 1];
                    DT_up[i] = T_2[i] - T_2[i - 1];
                    DT_down[i] = T_2[i + 1] - T_2[i];
                }
                // update Dkappa due to ice content change
                /*******************************************/
                if (i < n - 1) {
                    Dkappa[i] = kappa_new[i + 2] - kappa_new[i];
                }
                else if (!NOFLUX) {
                    Dkappa[i] = kappa_new[i + 2] - kappa_new[i];
                }
                else {
                    Dkappa[i] = kappa_new[i + 1] - kappa_new[i];
                }
                /********************************************/
            }

            for (i = left; i <= right; i++) {
                storage_term =
                    Cs_new[i +
                           1] *
                    (T_2[i] -
                     T0[i +
                        1]) / deltat + T_2[i] *
                    (Cs_new[i + 1] - Cs[i + 1]) / deltat;
                if (!EXP_TRANS) {
                    flux_term1 = Dkappa[i] / alpha[i] * DT[i] / alpha[i];
                    flux_term2 =
                        kappa_new[i +
                                  1] *
                        (DT_down[i] / gamma[i] - DT_up[i] /
                         beta[i]) / (0.5 * alpha[i]);
                }
                else { // grid transformation
                    flux_term1 = Dkappa[i] / 2. * DT[i] / 2. /
                                 (Bexp *
                                  (Zsum[i +
                                        1] + 1.)) / (Bexp * (Zsum[i + 1] + 1.));
                    flux_term2 =
                        kappa_new[i +
                                  1] *
                        ((DT_down[i] -
                          DT_up[i]) /
                         (Bexp *
                          (Zsum[i +
                                1] +
                           1.)) /
                         (Bexp *
                          (Zsum[i +
                                1] +
                           1.)) - DT[i] / 2. /
                         (Bexp * (Zsum[i + 1] + 1.) * (Zsum[i + 1] + 1.)));
                }
                // inelegant fix for "cold nose" problem - when a very cold node skates off to
                // much colder and breaks the second law of thermodynamics (because
                // flux_term1 exceeds flux_term2 in absolute magnitude) - therefore, don't let
                // that node get any colder.  This only seems to happen in the first and
                // second near-surface nodes.
                flux_term = flux_term1 + flux_term2;
                phase_term = CONST_RHOICE * CONST_LATICE *
                             (ice_new[i + 1] - ice[i + 1]) / deltat;
                res[i] = flux_term + phase_term - storage_term;
            }
        } // end of calculation of focus node only
    } // end of non-init
}
