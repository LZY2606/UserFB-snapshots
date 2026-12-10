//<FLAGS>
//#define __GPU
//<\FLAGS>

//<INCLUDES>
#include "fargo3d.h"
//<\INCLUDES>

void AdvectRAM_cpu(real dt, Field *F) {

//<USER_DEFINED>
  INPUT(Slope);
  INPUT(F);
  INPUT(UStarmin);
  INPUT(PhiStarmin);
  DRAFT(Pressure);
//<\USER_DEFINED>

//<EXTERNAL>
  real* f        = F->field_cpu;
  real* slopes   = Slope->field_cpu;
  real* ustarmin = UStarmin->field_cpu;
  real* phistarmin = PhiStarmin->field_cpu;
  real* aux   = Pressure->field_cpu;
  int pitch  = Pitch_cpu;
  int pitch2d  = Pitch2D;
  int stride = Stride_cpu;
  int size_x = Nx+2*NGHX;
  int size_y = Ny+2*NGHY;
  int size_z = Nz+2*NGHZ;
//<\EXTERNAL>

//<INTERNAL>
  int i;
  int j;
  int k;
  int ll;
  int llxp;
  int m;
  int m_ofs;
  int nmid;
  int lo;
  int hi;
  int mid;
  int id_star;
  int id_starp;
  int l_star;
  int l_starp;
  int umin_total;
  real phistarmin_last;
  real deltax;
  real deltax0;
  real deltax1;
  real deltax2;
  real deltax3;
  real deltax4;
//<\INTERNAL>

//<CONSTANT>
//  real xmin(Nx+2*NGHX+1);
//<\CONSTANT>
  
//<MAIN_LOOP>

  i = j = k = 0;

#ifdef Z
  for (k=0; k<size_z; k++) {
#endif
#ifdef Y
    for (j=0; j<size_y; j++) {
#endif
#ifdef X
      for (i=0; i<size_x; i++ ) {
#endif
//<#>
      ll = l;
      llxp = lxp;

      // The mesh is periodic in X with exactly size_x cells.  Locate the
      // source cells of the two faces by a binary search on the (possibly
      // non-uniform) face positions; a linear scan here is O(Nx) per face
      // and makes the whole remap O(Nx^2).
      lo = 0; hi = size_x-1;
      while (lo < hi) {
        mid = (lo + hi) >> 1;
        if (xmin(mid+1) <= phistarmin[ll]) lo = mid+1; else hi = mid;
      }
      id_star = lo;
      lo = 0; hi = size_x-1;
      while (lo < hi) {
        mid = (lo + hi) >> 1;
        if (xmin(mid+1) <= phistarmin[llxp]) lo = mid+1; else hi = mid;
      }
      id_starp = lo;

      l_star   = id_star  + j*pitch + k*stride;
      l_starp  = id_starp + j*pitch + k*stride;

      umin_total  = (id_starp-id_star);
      while(umin_total < 0) umin_total += size_x;

      if(umin_total == 0){
	      deltax0  = ( phistarmin[lxp]-phistarmin[ll]);
	      deltax1  = ( phistarmin[lxp]-xmed(id_star) );
	      deltax2 = 0.0;
	      deltax3 = 0.0;
	      deltax4 = 0.0;
      }
      else{
        deltax0 = ( xmin(id_star+1)-phistarmin[ll] );
	      deltax1 = ( xmin(id_star+1)-xmed(id_star)  );
	      deltax2 = ( phistarmin[lxp]-xmin(id_starp) );
	      deltax3 = ( phistarmin[lxp]-xmed(id_starp) );
	      deltax4 = ( xmin(id_starp) -xmed(id_starp) );
      }

      deltax  = phistarmin[ll]-xmed(id_star);

      aux[ll]  = f[l_star]*deltax0;
      aux[ll] += 0.5*slopes[l_star]*(deltax1*deltax1-deltax*deltax);

      aux[ll] += f[l_starp]*deltax2;
      aux[ll] += 0.5*slopes[l_starp]*(deltax3*deltax3-deltax4*deltax4);

      // Sum over the cells strictly between the two source cells.  The
      // periodic chain ids+1 .. ids+umin_total-1 must wrap at size_x;
      // a plain "m < id_starp" loop silently skips the whole chain when
      // the interval straddles the periodic seam (id_starp <= id_star),
      // which loses mass and carves gaps next to the blob.
      nmid = umin_total - 1;
      m_ofs = id_star;
      for (m=0; m<nmid; m++) {
        m_ofs++;
        if (m_ofs >= size_x) m_ofs -= size_x;
        aux[ll] += f[m_ofs+j*pitch+k*stride]*(xmin(m_ofs+1)-xmin(m_ofs));
      }

      aux[ll] /= (xmin(i+1)-xmin(i));
//<\#>
#ifdef X
      }
#endif
#ifdef Y
    }
#endif
#ifdef Z
  }
#endif
//<\MAIN_LOOP>
//<LAST_BLOCK>
#ifdef __GPU
  Dev2Dev3D(F,Pressure);
#else
  memcpy(f, aux, sizeof(real)*size_x*size_y*size_z);
#endif
//<\LAST_BLOCK>
}
