#include <span>
#define stftpitchshift legacy_stftpitchshift
#include "legacy/StftPitchShift/StftPitchShift.h"
#undef stftpitchshift
void legacy_render(const double *input,size_t size,double *output){
 legacy_stftpitchshift::StftPitchShift p(512,128,48000);
 p.shiftpitch(std::span<const double>(input,size),std::span<double>(output,size),1.5);
}
