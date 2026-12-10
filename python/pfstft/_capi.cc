// C entry points used by the pfstft Python package (loaded through ctypes).
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstring>
#include <exception>
#include <algorithm>
#include <vector>

#include "../../pocketfft_hdronly.h"

namespace {

// Number of frames gathered into one batched pocketfft call.  The workspace
// is O(CHUNK * n_fft) doubles/complexes (a few hundred KiB for the sizes in
// production), independent of the total number of frames, so peak RSS stays
// tiny even for a 60 s recording.  Larger chunks only amortize call overhead;
// pocketfft itself vectorizes across pairs of frames on NEON.
#ifndef PF_STFT_CHUNK
#define PF_STFT_CHUNK 64
#endif
constexpr size_t PF_CHUNK = PF_STFT_CHUNK;

inline double load_double(const char *p) {
	double v;
	std::memcpy(&v, p, sizeof(v)); // defined for any alignment / stride
	return v;
}

} // namespace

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

// Batched STFT magnitude.
//
// Processes every full frame of the one-dimensional real signal `in`: frame f
// starts at logical sample f*hop and contains n_fft samples; sample j of a
// frame is read at byte offset (f*hop + j) * in_stride_bytes from `in` (the
// stride may be negative, e.g. for a reversed view).  Each sample is
// multiplied by the periodic Hann window `win` (n_fft doubles).  Frames are
// gathered into small contiguous chunks and transformed with the repository's
// pocketfft real FFT via its multi-frame (vectorized) r2c path; the magnitudes
// of the n_fft/2+1 bins are written row-major (C order) to `out`, which the
// caller sized as nframes * (n_fft/2 + 1) doubles.
//
// Returns 0 on success, a negative code on bad arguments or failure.
int pf_stft_mag(const double* in, ptrdiff_t in_stride_bytes, size_t nsamp,
                 size_t n_fft, size_t hop, const double* win, double* out) {
	try {
		if (in == nullptr || win == nullptr || out == nullptr)
			return -1;
		if (n_fft == 0 || hop == 0)
			return -2;

		const size_t nbins = n_fft / 2 + 1;
		const size_t nframes =
			(nsamp >= n_fft) ? 1 + (nsamp - n_fft) / hop : 0;
		if (nframes == 0)
			return 0;

		// Per-chunk work buffers, reused across chunks of this call.
		std::vector<double> chunk_in(PF_CHUNK * n_fft);
		std::vector<std::complex<double>> chunk_out(PF_CHUNK * nbins);

		// shape = {frames_in_chunk, n_fft}; the transform runs along axis 1.
		pocketfft::shape_t shape{PF_CHUNK, n_fft};
		pocketfft::stride_t stride_in{
			static_cast<ptrdiff_t>(n_fft * sizeof(double)),
			static_cast<ptrdiff_t>(sizeof(double))};
		pocketfft::stride_t stride_out{
			static_cast<ptrdiff_t>(nbins * sizeof(std::complex<double>)),
			static_cast<ptrdiff_t>(sizeof(std::complex<double>))};

		const char* base = reinterpret_cast<const char*>(in);

		for (size_t f0 = 0; f0 < nframes; f0 += PF_CHUNK) {
			const size_t c = std::min(PF_CHUNK, nframes - f0);

			// Gather the chunk from the (possibly strided / reversed) source
			// and apply the window while copying into contiguous storage.
			for (size_t f = 0; f < c; ++f) {
				const size_t first = (f0 + f) * hop;
				double* dst = chunk_in.data() + f * n_fft;
				for (size_t j = 0; j < n_fft; ++j) {
					const double sample = load_double(
						base + static_cast<ptrdiff_t>(first + j) * in_stride_bytes);
					dst[j] = sample * win[j];
				}
			}

			shape[0] = c;
			pocketfft::r2c(shape, stride_in, stride_out, /*axis=*/1,
			               pocketfft::FORWARD, chunk_in.data(),
			               chunk_out.data(), 1.0, /*nthreads=*/1);

			// Fused magnitude extraction straight into the C-contiguous output.
			for (size_t f = 0; f < c; ++f) {
				const std::complex<double>* spec =
					chunk_out.data() + f * nbins;
				double* row = out + (f0 + f) * nbins;
				for (size_t k = 0; k < nbins; ++k) {
					const double re = spec[k].real();
					const double im = spec[k].imag();
					row[k] = std::sqrt(re * re + im * im);
				}
			}
		}
	} catch (const std::exception&) {
		return -1;
	} catch (...) {
		return -1;
	}
	return 0;
}

} // extern "C"
