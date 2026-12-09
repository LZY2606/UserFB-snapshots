#include "model.h"

static int direction_switch = 1;

//Perform a single semi-discretized step in time with the form:
//state_out = state_init + dt * rhs(state_forcing)
static void semi_discrete_step( double *state_init , double *state_forcing , double *state_out ,
                                double dt , int dir , double *flux , double *hvflux , double *tend ) {
  if (dir == DIR_X) {
    set_halo_values_x(state_forcing);
    compute_tendencies_x(state_forcing,flux,hvflux,tend,dt);
  } else {
    set_halo_values_z(state_forcing);
    compute_tendencies_z(state_forcing,flux,hvflux,tend,dt);
  }

  const int snx = nx + 2*hs;
  const int gw  = (data_spec_int == DATA_SPEC_GRAVITY_WAVES) ? 1 : 0;

  //Apply the tendencies to the fluid state
  for (int ll=0; ll<NUM_VARS; ll++) {
    double       *out = state_out  + ll*(nz+2*hs)*snx;
    const double *ini = state_init + ll*(nz+2*hs)*snx;
    double       *td  = tend       + ll*nz*nx;
    for (int k=0; k<nz; k++) {
      const int row = (k+hs)*snx + hs;
      #pragma clang loop vectorize(enable)
      for (int i=0; i<nx; i++) {
        //The original scheme accumulates the gravity-wave forcing inside the variable loop
        //(for every ll, not just w-momentum): three of those adds precede the w-momentum
        //update below. This ordering is preserved exactly, including its rounding.
        if (gw) {
          tend[IDX_T(ID_WMOM,k,i)] += gw_src[k*nx+i];
        }
        out[row+i] = ini[row+i] + dt * td[k*nx+i];
      }
    }
  }
}

//Dimensionally split (alternating Strang) step with a three-stage low-storage Runge-Kutta:
// q*     = q[n] + dt/3 * rhs(q[n])
// q**    = q[n] + dt/2 * rhs(q*  )
// q[n+1] = q[n] + dt/1 * rhs(q** )
void perform_timestep( double *state , double *state_tmp , double *flux , double *hvflux , double *tend , double dt ) {
  if (direction_switch) {
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_X , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_X , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_X , flux , hvflux , tend );
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_Z , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_Z , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_Z , flux , hvflux , tend );
  } else {
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_Z , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_Z , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_Z , flux , hvflux , tend );
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_X , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_X , flux , hvflux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_X , flux , hvflux , tend );
  }
  //The max statistics sample the state at the end of each complete time step
  monitor_step(state);
  if (direction_switch) { direction_switch = 0; } else { direction_switch = 1; }
}
