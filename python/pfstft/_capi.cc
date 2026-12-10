// C entry points used by the pfstft Python package (loaded through ctypes).
#include <complex>
#include <cstddef>
#include <exception>

#include "../../pocketfft_hdronly.h"

extern "C" {

// Forward real FFT of n samples read from `in` with a byte stride of
// `in_stride`.  Writes n/2+1 complex bins (interleaved re/im doubles) to
// `out`.  Returns 0 on success, -1 on error.
int pf_rfft(const double* in, ptrdiff_t in_stride, size_t n, double* out) {
	try {
		pocketfft::shape_t shape{n};
		pocketfft::stride_t sin{in_stride};
		pocketfft::stride_t sout{(ptrdiff_t)sizeof(std::complex<double>)};
		pocketfft::r2c(shape, sin, sout, 0, pocketfft::FORWARD, in,
			reinterpret_cast<std::complex<double>*>(out), 1.0);
	} catch (const std::exception&) {
		return -1;
	}
	return 0;
}

// Magnitude of `count` interleaved complex values.
void pf_abs(const double* z, size_t count, double* out) {
	for (size_t i = 0; i < count; ++i) {
		out[i] = std::abs(std::complex<double>(z[2*i], z[2*i+1]));
	}
}

}
