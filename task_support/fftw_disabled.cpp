// Use the project's native FFT exclusively; no optional system FFTW loader.
#include "../units/fftw_interface.h"
FFTW_Rec FFTW = {};
bool FFTW_Initialised() { return false; }
bool FFTW_Initialise() { return false; }
void FFTW_Cleanup() {}
