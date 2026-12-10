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
	"math"
	"math/rand"
	"testing"

	"github.com/madelynnblue/go-dsp/window"
)

// refEnergy returns the average, over segments of size nfft, of the
// windowed time-domain energy normalized by the window's energy.
func refEnergy(x []float64, nfft, noverlap int, wf func(int) []float64) float64 {
	segs := Segment(x, nfft, noverlap)
	w := wf(nfft)
	var sw float64
	for _, v := range w {
		sw += v * v
	}
	var total float64
	for _, s := range segs {
		var e float64
		for i := 0; i < nfft; i++ {
			e += s[i] * s[i] * w[i] * w[i]
		}
		total += e
	}
	return total / float64(len(segs)) / sw
}

func testSignal(n int, seed int64) []float64 {
	r := rand.New(rand.NewSource(seed))
	x := make([]float64, n)
	for i := range x {
		x[i] = 2*r.NormFloat64() + math.Sin(2*math.Pi*0.05*float64(i))
	}
	return x
}

// TestPwelchPowerReconciles verifies that integrating the PSD recovers the
// time-domain energy for any window, padding, overlap, transform parity and
// sampling rate.
func TestPwelchPowerReconciles(t *testing.T) {
	windows := []struct {
		name string
		fn   func(int) []float64
	}{
		{"hann", window.Hann},
		{"hamming", window.Hamming},
		{"rectangular", window.Rectangular},
		{"bartlett", window.Bartlett},
		{"blackman", window.Blackman},
	}

	const n = 1024
	x := testSignal(n, 1)

	for _, w := range windows {
		for _, nfft := range []int{64, 255, 256, 1000} {
			for _, noverlap := range []int{0, nfft / 2, nfft - 1} {
				if noverlap < 0 || noverlap >= nfft {
					continue
				}
				for _, pad := range []int{0, 2*nfft + 1, 1024} {
					for _, fs := range []float64{1000, 0.25} {
						for _, off := range []bool{false, true} {
							o := PwelchOptions{NFFT: nfft, Noverlap: noverlap, Pad: pad, Window: w.fn, Scale_off: off}
							p, freqs := Pwelch(x, fs, &o)
							df := freqs[1] - freqs[0]
							var got float64
							for _, v := range p {
								got += v * df
							}
							want := refEnergy(x, nfft, noverlap, w.fn)
							if off {
								want *= fs
							}
							if rel := math.Abs(got-want) / math.Abs(want); rel > 1e-9 {
								t.Fatalf("%s nfft=%d noverlap=%d pad=%d fs=%g scaleoff=%v: integrated power %g, want %g (rel %g)",
									w.name, nfft, noverlap, pad, fs, off, got, want, rel)
							}
						}
					}
				}
			}
		}
	}
}

// TestPwelchPaddingInvariance verifies that zero padding only densifies the
// spectrum: bins present without padding keep their value.
func TestPwelchPaddingInvariance(t *testing.T) {
	x := testSignal(2048, 2)
	for _, nfft := range []int{255, 256, 1000} {
		for _, ratio := range []int{2, 3} {
			base := PwelchOptions{NFFT: nfft}
			padded := PwelchOptions{NFFT: nfft, Pad: nfft * ratio}
			p1, _ := Pwelch(x, 1000, &base)
			p2, _ := Pwelch(x, 1000, &padded)
			for k, v := range p1 {
				got := p2[k*ratio]
				if rel := math.Abs(got-v) / math.Max(math.Abs(got), math.Abs(v)); rel > 1e-9 {
					t.Fatalf("nfft=%d pad=%d bin %d: %g, want %g (rel %g)", nfft, nfft*ratio, k, got, v, rel)
				}
			}
		}
	}
}
