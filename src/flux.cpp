#include "model.h"
#include "fast_math.h"

//Fused fourth-order reconstruction and inviscid physical flux at x-interfaces, then the flux
//divergence. The periodic fourth-difference hyperviscosity is fused into the divergence below.
//Reconstruction and EOS evaluation run in one pass so the reconstructed state never hits memory.
void compute_tendencies_x( double *state , double *flux , double *hvflux , double *tend , double dt ) {
  (void)hvflux;
  const int snx = nx + 2*hs;
  const int fnx = nx + 1;

  for (int k=0; k<nz; k++) {
    const double hd  = hy_dens_cell[k+hs];
    const double hdt = hy_dens_theta_cell[k+hs];
    double       *fr = flux + k*fnx;
    for (int ll=0; ll<NUM_VARS; ll++) {
      const double *row = state + ll*(nz+2*hs)*snx + (k+hs)*snx;
      double       *fll = flux + ll*(nz+1)*fnx + k*fnx;
      for (int i=0; i<=nx; i++) {
        fll[i] = ( -row[i] + 7.*row[i+1] + 7.*row[i+2] - row[i+3] ) * ( 1./12. );
      }
    }
    for (int i=0; i<=nx; i++) {
      double r   = fr[IDX_F(ID_DENS,0,i)] + hd;
      double inv = 1. / r;                       //one division per interface; velocities use multiplies
      double u   = fr[IDX_F(ID_UMOM,0,i)] * inv;
      double w   = fr[IDX_F(ID_WMOM,0,i)] * inv;
      double t   = ( fr[IDX_F(ID_RHOT,0,i)] + hdt ) * inv;
      double rt  = r * t;
      double p   = C0 * fast_pow_gamm( rt );
      fr[IDX_F(ID_DENS,0,i)] = r*u;
      fr[IDX_F(ID_UMOM,0,i)] = r*u*u+p;
      fr[IDX_F(ID_WMOM,0,i)] = r*u*w;
      fr[IDX_F(ID_RHOT,0,i)] = r*u*t;
    }
  }

  //Inviscid flux divergence fused with the periodic fourth-difference hyperviscosity,
  //so each tendency cell is written only once (one pass over state and flux instead of two).
  const double hv_coef = -hv_beta * dx / (16.*dt);
  for (int ll=0; ll<NUM_VARS; ll++) {
    const double *fr = flux + ll*(nz+1)*fnx;
    const double *sl = state + ll*(nz+2*hs)*snx;
    double       *tr = tend + ll*nz*nx;
    for (int k=0; k<nz; k++) {
      const double *f = fr + k*fnx;
      const double *row = sl + (k+hs)*snx;
      double       *o = tr + k*nx;
      #pragma clang loop vectorize(enable)
      for (int i=0; i<nx; i++) {
        double d4 = row[i] - 4.*row[i+1] + 6.*row[i+2] - 4.*row[i+3] + row[i+4];
        o[i] = ( -( f[i+1] - f[i] ) + hv_coef * d4 ) / dx;
      }
    }
  }
}

//z-direction counterpart. The hyperviscosity is in flux form with a zero flux at both solid
//walls: every cell but the top one keeps its original fourth-difference update, and the
//reflected-wall halos cannot leak a boundary term, so the vertical discrete total telescopes
//exactly (conservation guaranteed by the discrete operator, no a posteriori rescaling).
void compute_tendencies_z( double *state , double *flux , double *hvflux , double *tend , double dt ) {
  const int snx = nx + 2*hs;
  const int fnx = nx + 1;
  const double hv_c = hv_beta * dz * dz / ( 16. * dt );

  //Anchor per variable and column (uses only the four rows next to the bottom wall), laid out
  //contiguously in i so the k/i loops below vectorize over the contiguous i direction.
  double *anchor = (double *) __builtin_alloca( NUM_VARS * nx * sizeof(double) );
  for (int ll=0; ll<NUM_VARS; ll++) {
    const double *sl = state + ll*(nz+2*hs)*snx;
    double       *al = anchor + ll*nx;
    for (int i=0; i<nx; i++) {
      const int ic = i + hs;
      al[i] = ( hv_c / dz ) * ( sl[0*snx+ic] - 3.*sl[1*snx+ic]
                               + 3.*sl[2*snx+ic] -      sl[3*snx+ic] );
    }
  }

  //Contiguous scratch for one reconstructed interface row, reused over k
  double *rec = (double *) __builtin_alloca( NUM_VARS * nx * sizeof(double) );

  for (int k=0; k<=nz; k++) {
    const double hd  = hy_dens_int[k];
    const double hdt = hy_dens_theta_int[k];
    const double hp  = hy_pressure_int[k];
    const int    wall = (k == 0 || k == nz);

    //Reconstruction and hyperviscosity, one variable at a time: contiguous i access vectorizes
    for (int ll=0; ll<NUM_VARS; ll++) {
      const double *sl = state + ll*(nz+2*hs)*snx;
      double       *rl = rec + ll*nx;
      double       *hl = hvflux + ll*(nz+1)*fnx;
      #pragma clang loop vectorize(enable)
      for (int i=0; i<nx; i++) {
        const int ic = i + hs;
        rl[i] = ( -sl[(k  )*snx+ic] + 7.*sl[(k+1)*snx+ic]
                + 7.*sl[(k+2)*snx+ic] -      sl[(k+3)*snx+ic] ) * ( 1./12. );
        if (wall) {
          hl[k*fnx+i] = 0.;
        } else {
          //third-order cell difference straddling interface k, plus the H_0 = 0 anchor
          hl[k*fnx+i] = ( hv_c / dz ) * ( sl[(k+3)*snx+ic] - 3.*sl[(k+2)*snx+ic]
                                         + 3.*sl[(k+1)*snx+ic] -      sl[(k  )*snx+ic] )
                        + anchor[ll*nx+i];
        }
      }
    }

    //EOS physics on the contiguous reconstructed row
    #pragma clang loop vectorize(enable)
    for (int i=0; i<nx; i++) {
      double r   = rec[ID_DENS*nx+i] + hd;
      double inv = 1. / r;                       //one division per interface; velocities use multiplies
      double u   = rec[ID_UMOM*nx+i] * inv;
      double w   = rec[ID_WMOM*nx+i] * inv;
      double t   = ( rec[ID_RHOT*nx+i] + hdt ) * inv;
      double rt  = r * t;
      double p   = C0 * fast_pow_gamm( rt ) - hp;
      //No flow through the bottom and top walls
      if (wall) {
        w = 0.;
      }
      flux[IDX_F(ID_DENS,k,i)] = r*w;
      flux[IDX_F(ID_UMOM,k,i)] = r*w*u;
      flux[IDX_F(ID_WMOM,k,i)] = r*w*w+p;
      flux[IDX_F(ID_RHOT,k,i)] = r*w*t;
    }
  }

  //Divergence of inviscid plus hyperviscosity fluxes, with gravity on w-momentum
  for (int ll=0; ll<NUM_VARS; ll++) {
    const double *fr = flux   + ll*(nz+1)*fnx;
    const double *hr = hvflux + ll*(nz+1)*fnx;
    double       *tr = tend   + ll*nz*nx;
    for (int k=0; k<nz; k++) {
      #pragma clang loop vectorize(enable)
      for (int i=0; i<nx; i++) {
        double d = -( ( fr[(k+1)*fnx+i] + hr[(k+1)*fnx+i] )
                     -( fr[ k   *fnx+i] + hr[ k   *fnx+i] ) ) / dz;
        if (ll == ID_WMOM) {
          d -= state[IDX_S(ID_DENS,k+hs,i+hs)] * grav;
        }
        tr[k*nx+i] = d;
      }
    }
  }
}
