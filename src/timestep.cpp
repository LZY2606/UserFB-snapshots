#include "model.h"

static int direction_switch = 1;

//Perform a single semi-discretized step in time with the form:
//state_out = state_init + dt * rhs(state_forcing)
static void semi_discrete_step( double *state_init , double *state_forcing , double *state_out , double dt , int dir , double *flux , double *tend ) {
  int i, k, ll, inds, indt, indw;
  double x, z, wpert, dist, x0, z0, xrad, zrad, amp;
  if (dir == DIR_X) {
    set_halo_values_x(state_forcing);
    compute_tendencies_x(state_forcing,flux,tend,dt);
  } else if (dir == DIR_Z) {
    set_halo_values_z(state_forcing);
    compute_tendencies_z(state_forcing,flux,tend,dt);
  }
  apply_hyperviscosity(state_forcing,tend,dt,dir);

  //Apply the tendencies to the fluid state
  for (ll=0; ll<NUM_VARS; ll++) {
    for (k=0; k<nz; k++) {
      for (i=0; i<nx; i++) {
        if (data_spec_int == DATA_SPEC_GRAVITY_WAVES) {
          x = (i_beg + i+0.5)*dx;
          z = (k_beg + k+0.5)*dz;
          x0   = xlen/8;
          z0   = 1000;
          xrad = 500;
          zrad = 500;
          amp  = 0.01;
          dist = sqrt( ((x-x0)/xrad)*((x-x0)/xrad) + ((z-z0)/zrad)*((z-z0)/zrad) ) * pi / 2.;
          if (dist <= pi / 2.) {
            wpert = amp * pow(cos(dist),2.);
          } else {
            wpert = 0.;
          }
          indw = IDX_T(ID_WMOM,k,i);
          tend[indw] += wpert*hy_dens_cell[hs+k];
        }
        inds = IDX_S(ll,k+hs,i+hs);
        indt = IDX_T(ll,k,i);
        state_out[inds] = state_init[inds] + dt * tend[indt];
      }
    }
  }
}

//Dimensionally split (alternating Strang) step with a three-stage low-storage Runge-Kutta:
// q*     = q[n] + dt/3 * rhs(q[n])
// q**    = q[n] + dt/2 * rhs(q*  )
// q[n+1] = q[n] + dt/1 * rhs(q** )
void perform_timestep( double *state , double *state_tmp , double *flux , double *tend , double dt ) {
  if (direction_switch) {
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_X , flux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_X , flux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_X , flux , tend );
    monitor_step(state);
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_Z , flux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_Z , flux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_Z , flux , tend );
  } else {
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_Z , flux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_Z , flux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_Z , flux , tend );
    monitor_step(state);
    semi_discrete_step( state , state     , state_tmp , dt / 3 , DIR_X , flux , tend );
    semi_discrete_step( state , state_tmp , state_tmp , dt / 2 , DIR_X , flux , tend );
    semi_discrete_step( state , state_tmp , state     , dt / 1 , DIR_X , flux , tend );
  }
  monitor_step(state);
  if (direction_switch) { direction_switch = 0; } else { direction_switch = 1; }
}
