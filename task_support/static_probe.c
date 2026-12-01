#define main original_static_main
#include "../render/tests/test_render.c"
#undef main
#include <math.h>
int main(void) {
 MemoryBackend b;
 if (render_scene(&scenes[1], &b)) return 2;
 const int c=WIDTH/2+(HEIGHT/2)*WIDTH;
 const Pixel p=b.frame[c];
 const double light=(1.0+5.0/sqrt(114.0))*.5;
 const int expected=(int)(60.0*light);
 const double z=-2.2, aa=50.0/49.0, bb=100.0/49.0;
 const double depth=-(aa*z-1)/(-bb*z-1);
 const double actual=(double)b.depth[c].d/4294967295.0;
 if(p.r!=expected||p.g!=expected||p.b!=expected||fabs(actual-depth)>1e-6){
  fprintf(stderr,"static pixel r=%u expected=%d depth=%.9f expected=%.9f\n",p.r,expected,actual,depth);return 3;}
 unsigned n=0;for(int i=0;i<PIXEL_COUNT;i++)if(b.frame[i].r||b.frame[i].g||b.frame[i].b)n++;
 if(n<64||b.depth[0].d!=0) return 4;
 printf("STATIC_TRIANGLE center=%d depth=%.9f colored_pixels=%u\n",expected,actual,n);
 memory_backend_free(&b);return 0;
}
