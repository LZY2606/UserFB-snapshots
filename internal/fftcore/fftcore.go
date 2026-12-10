// Package fftcore implements fixed-length forward FFTs with reusable
// work buffers. It is an implementation detail of the spectral package: the
// public fft package keeps its own independent implementation.
//
// A Plan contains only immutable, precomputed data and may be shared by any
// number of goroutines. All mutable state lives in a Workspace, which is owned
// by a single caller and is reused across many transforms of the same length.
package fftcore

import (
	"math"
	"math/cmplx"
	"sync"
)

// Plan holds precomputed twiddle factors and, for non power-of-two lengths,
// Bluestein chirp data. Plans are immutable once published.
type Plan struct {
	n    int
	pow2 bool

	// tw[k] = exp(-2*pi*i*k/n) for k < n/2 (power-of-two lengths only).
	tw []complex128

	// Bluestein data (non power-of-two lengths only).
	m     int
	chirp []complex128 // exp(-i*pi*k^2/n)
	bhat  []complex128 // FFT of the convolution kernel, length m
	twm   []complex128
}

// Workspace is a reusable scratch buffer for transforms described by a Plan.
// A Workspace must not be used concurrently by multiple goroutines.
type Workspace struct {
	plan *Plan
	buf  []complex128
}

var (
	plansMu sync.RWMutex
	plans   = map[int]*Plan{}
)

// GetPlan returns the (cached, immutable) Plan for transform length n.
func GetPlan(n int) *Plan {
	if n < 1 {
		n = 1
	}

	plansMu.RLock()
	p := plans[n]
	plansMu.RUnlock()
	if p != nil {
		return p
	}

	plansMu.Lock()
	defer plansMu.Unlock()
	if p = plans[n]; p != nil {
		return p
	}
	p = newPlan(n)
	plans[n] = p
	return p
}

func isPow2(n int) bool {
	return n > 0 && n&(n-1) == 0
}

func nextPow2(n int) int {
	if n < 1 {
		return 1
	}
	p := 1
	for p < n {
		p <<= 1
	}
	return p
}

// twiddles returns exp(-2*pi*i*k/n) for k in [0, n/2).
func twiddles(n int) []complex128 {
	w := make([]complex128, n/2)
	for k := range w {
		s, c := math.Sincos(-2 * math.Pi * float64(k) / float64(n))
		w[k] = complex(c, s)
	}
	return w
}

func newPlan(n int) *Plan {
	p := &Plan{n: n, pow2: isPow2(n)}
	if p.pow2 {
		p.tw = twiddles(n)
		return p
	}

	m := nextPow2(2*n - 1)
	p.m = m
	p.twm = twiddles(m)
	p.chirp = make([]complex128, n)
	twoN := int64(2 * n)
	for k := 0; k < n; k++ {
		q := int64(k) * int64(k) % twoN
		s, c := math.Sincos(-math.Pi * float64(q) / float64(n))
		p.chirp[k] = complex(c, s)
	}

	// Convolution kernel b: b[d] = conj(chirp[d]) for |d| < n, laid out
	// cyclically in a buffer of length m >= 2n-1.
	b := make([]complex128, m)
	b[0] = 1
	for d := 1; d < n; d++ {
		q := int64(d) * int64(d) % twoN
		s, c := math.Sincos(math.Pi * float64(q) / float64(n))
		v := complex(c, s)
		b[d] = v
		b[m-d] = v
	}
	fftPow2(b, p.twm)
	p.bhat = b
	return p
}

// Len returns the transform length described by the plan.
func (p *Plan) Len() int { return p.n }

// NewWorkspace allocates a buffer suitable for transforms with this plan.
func (p *Plan) NewWorkspace() *Workspace {
	size := p.n
	if !p.pow2 {
		size = p.m
	}
	return &Workspace{plan: p, buf: make([]complex128, size)}
}

// Buf returns the workspace's complex buffer. For power-of-two plans its
// length is Len(); for Bluestein plans it is the internal convolution length.
// Input must be placed in the first Len() elements; the rest must be zero.
func (w *Workspace) Buf() []complex128 { return w.buf }

// Transform replaces the first Len() elements of Buf() with their DFT.
func (w *Workspace) Transform() {
	p := w.plan
	if p.pow2 {
		fftPow2(w.buf, p.tw)
		return
	}

	a := w.buf
	for k := 0; k < p.n; k++ {
		a[k] *= p.chirp[k]
	}
	fftPow2(a, p.twm)
	for k := range a {
		a[k] *= p.bhat[k]
	}
	ifftPow2(a, p.twm)
	for k := 0; k < p.n; k++ {
		a[k] *= p.chirp[k]
	}
}

// fftPow2 performs an in-place radix-2 decimation-in-time FFT.
func fftPow2(a []complex128, tw []complex128) {
	n := len(a)
	if n < 2 {
		return
	}

	// Bit-reversal permutation.
	for i, j := 1, 0; i < n; i++ {
		bit := n >> 1
		for ; j&bit != 0; bit >>= 1 {
			j ^= bit
		}
		j ^= bit
		if i < j {
			a[i], a[j] = a[j], a[i]
		}
	}

	for length := 2; length <= n; length <<= 1 {
		half := length >> 1
		step := n / length
		for start := 0; start < n; start += length {
			k := 0
			for j := 0; j < half; j++ {
				u := a[start+j]
				v := a[start+j+half] * tw[k]
				k += step
				a[start+j] = u + v
				a[start+j+half] = u - v
			}
		}
	}
}

// ifftPow2 performs an in-place inverse radix-2 FFT.
func ifftPow2(a []complex128, tw []complex128) {
	for i := range a {
		a[i] = cmplx.Conj(a[i])
	}
	fftPow2(a, tw)
	inv := complex(1/float64(len(a)), 0)
	for i := range a {
		a[i] = cmplx.Conj(a[i]) * inv
	}
}
