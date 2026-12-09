#include "model.h"

//Periodic halos in the x-direction (plus the inflow jet for the injection case)
void set_halo_values_x( double *state ) {
  int k, ll, ind_r, ind_u, ind_t, i;
  double z;
  for (ll=0; ll<NUM_VARS; ll++) {
    for (k=0; k<nz; k++) {
      state[IDX_S(ll,k+hs,0      )] = state[IDX_S(ll,k+hs,nx+hs-2)];
      state[IDX_S(ll,k+hs,1      )] = state[IDX_S(ll,k+hs,nx+hs-1)];
      state[IDX_S(ll,k+hs,nx+hs  )] = state[IDX_S(ll,k+hs,hs     )];
      state[IDX_S(ll,k+hs,nx+hs+1)] = state[IDX_S(ll,k+hs,hs+1   )];
    }
  }
  if (data_spec_int == DATA_SPEC_INJECTION) {
    for (k=0; k<nz; k++) {
      for (i=0; i<hs; i++) {
        z = (k_beg + k+0.5)*dz;
        if (fabs(z-3*zlen/4) <= zlen/16) {
          ind_r = IDX_S(ID_DENS,k+hs,i);
          ind_u = IDX_S(ID_UMOM,k+hs,i);
          ind_t = IDX_S(ID_RHOT,k+hs,i);
          state[ind_u] = (state[ind_r]+hy_dens_cell[k+hs]) * 50.;
          state[ind_t] = (state[ind_r]+hy_dens_cell[k+hs]) * 298. - hy_dens_theta_cell[k+hs];
        }
      }
    }
  }
}

//Solid-wall halos at the bottom and top of the domain
void set_halo_values_z( double *state ) {
  int i, ll;
  for (ll=0; ll<NUM_VARS; ll++) {
    for (i=0; i<nx+2*hs; i++) {
      if (ll == ID_WMOM) {
        state[IDX_S(ll,0      ,i)] = 0.;
        state[IDX_S(ll,1      ,i)] = 0.;
        state[IDX_S(ll,nz+hs  ,i)] = 0.;
        state[IDX_S(ll,nz+hs+1,i)] = 0.;
      } else if (ll == ID_UMOM) {
        state[IDX_S(ll,0      ,i)] = state[IDX_S(ll,hs     ,i)] / hy_dens_cell[hs     ] * hy_dens_cell[0      ];
        state[IDX_S(ll,1      ,i)] = state[IDX_S(ll,hs     ,i)] / hy_dens_cell[hs     ] * hy_dens_cell[1      ];
        state[IDX_S(ll,nz+hs  ,i)] = state[IDX_S(ll,nz+hs-1,i)] / hy_dens_cell[nz+hs-1] * hy_dens_cell[nz+hs  ];
        state[IDX_S(ll,nz+hs+1,i)] = state[IDX_S(ll,nz+hs-1,i)] / hy_dens_cell[nz+hs-1] * hy_dens_cell[nz+hs+1];
      } else {
        state[IDX_S(ll,0      ,i)] = state[IDX_S(ll,hs     ,i)];
        state[IDX_S(ll,1      ,i)] = state[IDX_S(ll,hs     ,i)];
        state[IDX_S(ll,nz+hs  ,i)] = state[IDX_S(ll,nz+hs-1,i)];
        state[IDX_S(ll,nz+hs+1,i)] = state[IDX_S(ll,nz+hs-1,i)];
      }
    }
  }
}
