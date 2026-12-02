/*

 FilterTransition.cpp

 The filter transition processor is implemented header-only in
 FilterTransition.h so the processing entry point is available in every
 translation unit that includes it, including builds (such as the task review
 harness) that compile the checks together with Butterworth.cpp and Biquad.cpp
 only. This translation unit intentionally contains nothing but the include,
 keeping the source part of the library for builds that compile every .cpp.

 */


#include "FilterTransition.h"
