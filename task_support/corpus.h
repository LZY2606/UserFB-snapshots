#ifndef DSP_CORPUS_H
#define DSP_CORPUS_H
#include <stdint.h>
#include <math.h>
#define DSP_CORPUS_SAMPLES 2017
static void dsp_corpus(int16_t *out) {
 const double pi=3.14159265358979323846;
 const int periods[3]={32,13,5};
 for(int i=0;i<DSP_CORPUS_SAMPLES;i++){
  int region=i/672;if(region>2)region=2;
  out[i]=(int16_t)lrint(10000.0*sin(2.0*pi*(i%672)/periods[region]));
 }
}
#endif
