#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "model.h"

//output.bin layout (little-endian):
//  header : int32 nx, int32 nz, double dx, double dz, double hy_dens_cell[nz], double hy_dens_theta_cell[nz]
//  records: double etime, then dens', rho*u, rho*w, (rho*theta)' each as nz*nx doubles (k-major)
static int num_out = 0;

void output( double *state , double etime ) {
  FILE *fp = fopen( "output.bin" , num_out == 0 ? "wb" : "ab" );
  if (!fp) { perror("output.bin"); exit(-1); }
  if (num_out == 0) {
    int32_t dims[2] = { nx , nz };
    double  sp[2]   = { dx , dz };
    fwrite( dims , sizeof(int32_t) , 2 , fp );
    fwrite( sp   , sizeof(double)  , 2 , fp );
    fwrite( hy_dens_cell       + hs , sizeof(double) , nz , fp );
    fwrite( hy_dens_theta_cell + hs , sizeof(double) , nz , fp );
  }
  double *buf = (double *) malloc( nx*nz*sizeof(double) );
  fwrite( &etime , sizeof(double) , 1 , fp );
  for (int ll=0; ll<NUM_VARS; ll++) {
    for (int k=0; k<nz; k++) {
      for (int i=0; i<nx; i++) {
        buf[k*nx+i] = state[IDX_S(ll,k+hs,i+hs)];
      }
    }
    fwrite( buf , sizeof(double) , nx*nz , fp );
  }
  free(buf);
  fclose(fp);
  num_out++;
}
