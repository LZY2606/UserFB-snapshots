/*
 * Copyright (c) 2012 Madelynn Blue <blue.mlynn@gmail.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

package spectral

import (
	"github.com/madelynnblue/go-dsp/dsputils"
	"github.com/madelynnblue/go-dsp/internal/fftcore"
	"github.com/madelynnblue/go-dsp/window"
)

type PwelchOptions struct {
	// NFFT is the number of data points used in each block for the FFT. Must be
	// even; a power 2 is most efficient. This should *NOT* be used to get zero
	// padding, or the scaling of the result will be incorrect. Use Pad for
	// this instead.
	//
	// The default value is 256.
	NFFT int

	// Window is a function that returns an array of window values the length
	// of its input parameter. Each segment is scaled by these values.
	//
	// The default (nil) is window.Hann, from the go-dsp/window package.
	Window func(int) []float64

	// Pad is the number of points to which the data segment is padded when
	// performing the FFT. This can be different from NFFT, which specifies the
	// number of data points used. While not increasing the actual resolution of
	// the psd (the minimum distance between resolvable peaks), this can give
	// more points in the plot, allowing for more detail.
	//
	// The value default is 0, which sets Pad equal to NFFT.
	Pad int

	// Noverlap is the number of points of overlap between blocks.
	//
	// The default value is 0 (no overlap).
	Noverlap int

	// Specifies whether the resulting density values should be scaled by the
	// scaling frequency, which gives density in units of Hz^-1. This allows for
	// integration over the returned frequency values. The default is set for
	// MATLAB compatibility. Note that this is the opposite of matplotlib style,
	// but with equivalent defaults.
	//
	// The default value is false (enable scaling).
	Scale_off bool
}

// Pwelch estimates the power spectral density of x using Welch's method.
// Fs is the sampling frequency (samples per time unit) of x. Fs is used
// to calculate freqs.
// Returns the power spectral density Pxx and corresponding frequencies freqs.
// Designed to be similar to the matplotlib implementation below.
// Reference: http://matplotlib.org/api/mlab_api.html#matplotlib.mlab.psd
// See also: http://www.mathworks.com/help/signal/ref/pwelch.html
func Pwelch(x []float64, Fs float64, o *PwelchOptions) (Pxx, freqs []float64) {
	if len(x) == 0 {
		return []float64{}, []float64{}
	}

	nfft := o.NFFT
	pad := o.Pad
	noverlap := o.Noverlap
	wf := o.Window
	enable_scaling := !o.Scale_off

	if nfft == 0 {
		nfft = 256
	}
	if nfft < 1 {
		nfft = 1
	}

	if wf == nil {
		wf = window.Hann
	}

	if pad == 0 {
		pad = nfft
	}
	// Zero padding cannot remove data from a segment.
	if pad < nfft {
		pad = nfft
	}

	if len(x) < nfft {
		x = dsputils.ZeroPadF(x, nfft)
	}

	stride := nfft - noverlap
	if stride < 1 {
		panic("spectral: noverlap must be less than NFFT")
	}

	lp := pad/2 + 1
	lx := len(x)
	var nseg int
	switch {
	case lx == nfft:
		nseg = 1
	case lx > nfft:
		nseg = (lx-nfft)/stride + 1
	}
	if nseg == 0 {
		return make([]float64, lp), makeFrequencyAxis(Fs, pad)
	}

	// The window applies to the NFFT data points of each segment, before any
	// zero padding. The normalization is likewise based on the NFFT-point
	// window, so padding only densifies the spectrum and never rescales it.
	win := wf(nfft)
	var norm float64
	for _, v := range win {
		norm += v * v
	}
	if enable_scaling {
		norm *= Fs
	}

	plan := fftcore.GetPlan(pad)
	ws := plan.NewWorkspace()
	buf := ws.Buf()
	storage := len(buf)

	Pxx = make([]float64, lp)
	for seg := 0; seg < nseg; seg++ {
		base := seg * stride
		// Windowed data in front, zeros everywhere else. pad >= nfft, and the
		// workspace always holds at least pad points, so the data is written in
		// full before the zero-fill clears the remainder.
		for i := 0; i < nfft; i++ {
			buf[i] = complex(x[base+i]*win[i], 0)
		}
		for i := nfft; i < storage; i++ {
			buf[i] = 0
		}

		ws.Transform()

		for j := range Pxx {
			v := buf[j]
			Pxx[j] += real(v)*real(v) + imag(v)*imag(v)
		}
	}

	// One-sided spectrum: every positive frequency has a mirror image at the
	// corresponding negative frequency, so those bins are doubled. DC is not
	// doubled. For an even-length transform the Nyquist bin is its own mirror
	// and is not doubled either; for an odd-length transform there is no
	// Nyquist bin, so the last bin has a genuine mirror and is doubled.
	// Folding every mirrored bin exactly is what makes the integral of the
	// density equal the time-domain energy for both parities.
	lastMirrored := lp
	if pad%2 == 0 {
		lastMirrored = lp - 1
	}

	normSeg := float64(nseg) * norm
	for j := range Pxx {
		d := Pxx[j] / normSeg
		if j > 0 && j < lastMirrored {
			d *= 2
		}
		Pxx[j] = d
	}

	freqs = makeFrequencyAxis(Fs, pad)
	return
}

func makeFrequencyAxis(Fs float64, pad int) []float64 {
	lp := pad/2 + 1
	freqs := make([]float64, lp)
	coef := Fs / float64(pad)
	for i := range freqs {
		freqs[i] = float64(i) * coef
	}
	return freqs
}
