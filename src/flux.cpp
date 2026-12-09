#include "model.h"

//Fourth-order reconstruction of the state at x-interfaces, inviscid flux, then flux divergence
void compute_tendencies_x( double *state , double *flux , double *tend , double dt ) {
  int    i,k,ll,s;
  double r,u,w,t,p, stencil[4], vals[NUM_VARS];
  for (k=0; k<nz; k++) {
    for (i=0; i<nx+1; i++) {
      for (ll=0; ll<NUM_VARS; ll++) {
        for (s=0; s < sten_size; s++) {
          stencil[s] = state[IDX_S(ll,k+hs,i+s)];
        }
        vals[ll] = -stencil[0]/12 + 7*stencil[1]/12 + 7*stencil[2]/12 - stencil[3]/12;
      }
      r = vals[ID_DENS] + hy_dens_cell[k+hs];
      u = vals[ID_UMOM] / r;
      w = vals[ID_WMOM] / r;
      t = ( vals[ID_RHOT] + hy_dens_theta_cell[k+hs] ) / r;
      p = C0*pow((r*t),gamm);
      flux[IDX_F(ID_DENS,k,i)] = r*u;
      flux[IDX_F(ID_UMOM,k,i)] = r*u*u+p;
      flux[IDX_F(ID_WMOM,k,i)] = r*u*w;
      flux[IDX_F(ID_RHOT,k,i)] = r*u*t;
    }
  }
  for (ll=0; ll<NUM_VARS; ll++) {
    for (k=0; k<nz; k++) {
      for (i=0; i<nx; i++) {
        tend[IDX_T(ll,k,i)] = -( flux[IDX_F(ll,k,i+1)] - flux[IDX_F(ll,k,i)] ) / dx;
      }
    }
  }
}

//Fourth-order reconstruction of the state at z-interfaces, inviscid flux, flux divergence and gravity
void compute_tendencies_z( double *state , double *flux , double *tend , double dt ) {
  int    i,k,ll,s;
  double r,u,w,t,p, stencil[4], vals[NUM_VARS];
  for (k=0; k<nz+1; k++) {
    for (i=0; i<nx; i++) {
      for (ll=0; ll<NUM_VARS; ll++) {
        for (s=0; s<sten_size; s++) {
          stencil[s] = state[IDX_S(ll,k+s,i+hs)];
        }
        vals[ll] = -stencil[0]/12 + 7*stencil[1]/12 + 7*stencil[2]/12 - stencil[3]/12;
      }
      r = vals[ID_DENS] + hy_dens_int[k];
      u = vals[ID_UMOM] / r;
      w = vals[ID_WMOM] / r;
      t = ( vals[ID_RHOT] + hy_dens_theta_int[k] ) / r;
      p = C0*pow((r*t),gamm) - hy_pressure_int[k];
      //No flow through the bottom and top walls
      if (k == 0 || k == nz) {
        w = 0;
      }
      flux[IDX_F(ID_DENS,k,i)] = r*w;
      flux[IDX_F(ID_UMOM,k,i)] = r*w*u;
      flux[IDX_F(ID_WMOM,k,i)] = r*w*w+p;
      flux[IDX_F(ID_RHOT,k,i)] = r*w*t;
    }
  }
  for (ll=0; ll<NUM_VARS; ll++) {
    for (k=0; k<nz; k++) {
      for (i=0; i<nx; i++) {
        tend[IDX_T(ll,k,i)] = -( flux[IDX_F(ll,k+1,i)] - flux[IDX_F(ll,k,i)] ) / dz;
        if (ll == ID_WMOM) {
          tend[IDX_T(ll,k,i)] = tend[IDX_T(ll,k,i)] - state[IDX_S(ID_DENS,k+hs,i+hs)]*grav;
        }
      }
    }
  }
}
