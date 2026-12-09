#include "model.h"

//Fourth-derivative hyperviscosity, added to the tendencies of all variables.
//hv_beta in [0,1] sets the fraction of the two-grid-wave that is removed per time step.
void apply_hyperviscosity( double *state , double *tend , double dt , int dir ) {
  int i, k, ll;
  if (dir == DIR_X) {
    double hv_coef = -hv_beta * dx / (16*dt);
    for (ll=0; ll<NUM_VARS; ll++) {
      for (k=0; k<nz; k++) {
        for (i=0; i<nx; i++) {
          double d4 =    state[IDX_S(ll,k+hs,i  )] - 4*state[IDX_S(ll,k+hs,i+1)] + 6*state[IDX_S(ll,k+hs,i+2)]
                     - 4*state[IDX_S(ll,k+hs,i+3)] +   state[IDX_S(ll,k+hs,i+4)];
          tend[IDX_T(ll,k,i)] += hv_coef * d4 / dx;
        }
      }
    }
  } else {
    double hv_coef = -hv_beta * dz / (16*dt);
    for (ll=0; ll<NUM_VARS; ll++) {
      for (k=0; k<nz; k++) {
        for (i=0; i<nx; i++) {
          double d4 =    state[IDX_S(ll,k  ,i+hs)] - 4*state[IDX_S(ll,k+1,i+hs)] + 6*state[IDX_S(ll,k+2,i+hs)]
                     - 4*state[IDX_S(ll,k+3,i+hs)] +   state[IDX_S(ll,k+4,i+hs)];
          tend[IDX_T(ll,k,i)] += hv_coef * d4 / dz;
        }
      }
    }
  }
}
