#include "xvc_dec_lib/range_decoder.h"
#include <vector>
int main(){std::vector<xvc::RangeNal> n;return xvc::DecodeRange(n,0,0,0,nullptr)?1:0;}
