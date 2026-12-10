/*
 * Robertson chemical kinetics (stiff), integrated twice with the same
 * tolerances: once straight to the final time, once reporting the
 * solution on a log-spaced grid of output times (as a plotting or
 * parameter-fitting front end would request it).
 *
 *   usage: robertson_dense [n_outputs] [rtol] [atol]
 */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include "lsoda.h"

static long nrhs = 0;

static int fex(double t, double *y, double *ydot, void *data)
{
	(void) t; (void) data;
	nrhs++;
	ydot[0] = 1.0E4 * y[1] * y[2] - .04E0 * y[0];
	ydot[2] = 3.0E7 * y[1] * y[1];
	ydot[1] = -1.0 * (ydot[0] + ydot[2]);
	return 0;
}

static int run(int nout, double rt, double at, double *yend, double *ymin)
{
	double y[3] = {1.0, 0.0, 0.0}, t = 0.0;
	double rtol[3] = {rt, rt, rt}, atol[3] = {at, at, at};
	const double t0 = 1.0e-4, tend = 4.0e10;
	struct lsoda_opt_t opt = {0};
	opt.rtol = rtol;
	opt.atol = atol;
	opt.itask = 1;
	opt.mxstep = 2000000;
	struct lsoda_context_t ctx = {
		.function = fex,
		.neq = 3,
		.data = NULL,
		.state = 1,
	};
	lsoda_prepare(&ctx, &opt);
	*ymin = 1.0;
	nrhs = 0;
	for (int k = 1; k <= nout; k++) {
		double tout = (nout == 1) ? tend
			: t0 * pow(tend / t0, (double) (k - 1) / (double) (nout - 1));
		lsoda(&ctx, y, &t, tout);
		if (ctx.state <= 0) {
			printf("  stopped at t=%g, istate=%d\n", t, ctx.state);
			break;
		}
		for (int i = 0; i < 3; i++)
			if (y[i] < *ymin) *ymin = y[i];
	}
	for (int i = 0; i < 3; i++) yend[i] = y[i];
	lsoda_free(&ctx);
	return 0;
}

int main(int argc, char **argv)
{
	int nout = argc > 1 ? atoi(argv[1]) : 2000;
	double rt = argc > 2 ? atof(argv[2]) : 1e-6;
	double at = argc > 3 ? atof(argv[3]) : 1e-10;
	double y[3], ymin;

	printf("Robertson, rtol=%g atol=%g, t in [0, 4e10]\n", rt, at);
	run(1, rt, at, y, &ymin);
	printf("  1 output     : y(4e10) = %.6e %.6e %.6e  min y = %.3e  RHS calls = %ld\n",
	       y[0], y[1], y[2], ymin, nrhs);
	run(nout, rt, at, y, &ymin);
	printf("  %d outputs : y(4e10) = %.6e %.6e %.6e  min y = %.3e  RHS calls = %ld\n",
	       nout, y[0], y[1], y[2], ymin, nrhs);
	return 0;
}
