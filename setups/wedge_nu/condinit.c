#include "fargo3d.h"

void Init() {

  OUTPUT(Density);
  OUTPUT(Energy);
  OUTPUT(Vx);
  OUTPUT(Vy);

  int i,j,k;
  real r, omega, dphi, dr;

  real *vphi = Vx->field_cpu;
  real *vr   = Vy->field_cpu;
  real *rho  = Density->field_cpu;
  real *cs   = Energy->field_cpu;

  i = j = k = 0;

  for (j=0; j<Ny+2*NGHY; j++) {
    for (i=0; i<Nx+2*NGHX; i++) {
      r = Ymed(j);
      omega = sqrt(G*MSTAR/r/r/r);
      dphi = Xmed(i)-BLOBPHI;
      dr = r-BLOBR;
      rho[l] = SIGMA0*(1.0+BLOBAMP*exp(-dphi*dphi/(BLOBWPHI*BLOBWPHI)-dr*dr/(BLOBWR*BLOBWR)));
      cs[l] = ASPECTRATIO*omega*r;
      vphi[l] = omega*r - OMEGAFRAME*r;
      vr[l] = 0.0;
    }
  }
}

void CondInit() {
   Fluids[0] = CreateFluid("gas",GAS);
   SelectFluid(0);
   Init();
}
