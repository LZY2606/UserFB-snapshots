#include <stdio.h>
#include "model.h"

//Compensated (Kahan) accumulation so that drifts near round-off stay visible
struct KSum {
  double s = 0, c = 0;
  void add( double v ) { double y = v - c; double t = s + y; c = (t - s) - y; s = t; }
};

//Domain totals of mass, rho*theta and total energy
Totals reductions( double *state ) {
  KSum mass, rhot, te;
  for (int k=0; k<nz; k++) {
    for (int i=0; i<nx; i++) {
      double r  =   state[IDX_S(ID_DENS,k+hs,i+hs)] + hy_dens_cell[hs+k];
      double u  =   state[IDX_S(ID_UMOM,k+hs,i+hs)] / r;
      double w  =   state[IDX_S(ID_WMOM,k+hs,i+hs)] / r;
      double rt =   state[IDX_S(ID_RHOT,k+hs,i+hs)] + hy_dens_theta_cell[hs+k];
      double th = rt / r;
      double p  = C0*pow(rt,gamm);
      double t  = th / pow(p0/p,rd/cp);
      double ke = r*(u*u+w*w);
      double ie = r*cv*t;
      mass.add( r        *dx*dz );
      rhot.add( rt       *dx*dz );
      te  .add( (ke + ie)*dx*dz );
    }
  }
  Totals tot = { mass.s , rhot.s , te.s };
  return tot;
}

static Totals ref;
static double max_dm = 0, max_drt = 0;

//Track the largest relative drift of mass and rho*theta seen after any time step.
//Mass and rho*theta are linear totals of the state plus its hydrostatic background,
//so they can be monitored without any equation of state evaluation (no pow/divide).
//Four independent Kahan lanes break the serial accumulation dependency for ILP.
static Totals linear_totals( double *state ) {
  KSum mass[4], rhot[4];
  for (int k=0; k<nz; k++) {
    const double hd  = hy_dens_cell[hs+k];
    const double hdt = hy_dens_theta_cell[hs+k];
    for (int i=0; i<nx; i++) {
      int lane = i & 3;
      mass[lane].add( state[IDX_S(ID_DENS,k+hs,i+hs)] + hd  );
      rhot[lane].add( state[IDX_S(ID_RHOT,k+hs,i+hs)] + hdt );
    }
  }
  double m = 0., rt = 0.;
  for (int l=0; l<4; l++) { m += mass[l].s; rt += rhot[l].s; }
  return { m * dx * dz , rt * dx * dz , 0. };
}

//Track the largest relative drift of mass and rho*theta seen after any time step
void monitor_init( double *state ) {
  ref = linear_totals(state);
  max_dm = 0;
  max_drt = 0;
}

void monitor_step( double *state ) {
  Totals cur = linear_totals(state);
  double dm  = fabs( (cur.mass - ref.mass) / ref.mass );
  double drt = fabs( (cur.rhot - ref.rhot) / ref.rhot );
  if (dm  > max_dm ) max_dm  = dm;
  if (drt > max_drt) max_drt = drt;
}

void monitor_report() {
  printf( "max|d_mass|: %le\n" , max_dm  );
  printf( "max|d_rhot|: %le\n" , max_drt );
}
