package mp3

import (
	"bytes"
	"errors"
	"io"
	"math"
	"os"
	"testing"

	"github.com/hajimehoshi/go-mp3/task_support/taskcheck"
)

// intRule converts a full-scale float sample to the 16-bit value the integer
// decoder emits. It intentionally repeats the decoder's rule independently:
// scale by 32767, truncate toward zero, clamp at +/-32767.
func intRule(x float32) int {
	v := int(x * 32767)
	if v > 32767 {
		v = 32767
	} else if v < -32767 {
		v = -32767
	}
	return v
}

func pcmSampleAt(pcm []byte, sample, ch int) int {
	at := sample*4 + ch*2
	return int(int16(uint16(pcm[at]) | uint16(pcm[at+1])<<8))
}

func readMP3(t *testing.T, path string) []byte {
	t.Helper()
	data, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read %s: %v", path, err)
	}
	return data
}

// decodePlanar collects an entire planar float stream with fixed-size output
// buffers no larger than bufSize.
func decodePlanar(t *testing.T, d *FloatDecoder, bufSize int) (left, right []float32) {
	t.Helper()
	l := make([]float32, bufSize)
	r := make([]float32, bufSize)
	for {
		n, err := d.ReadPlanar(l, r)
		if n < 0 || n > bufSize {
			t.Fatalf("ReadPlanar returned n=%d for buffer %d", n, bufSize)
		}
		left = append(left, l[:n]...)
		right = append(right, r[:n]...)
		if err == io.EOF {
			return left, right
		}
		if err != nil {
			t.Fatalf("ReadPlanar: %v", err)
		}
		if n == 0 {
			t.Fatal("ReadPlanar made no progress")
		}
	}
}

func TestTaskRegression(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		stereoData := readMP3(t, "task_support/tone.mp3")
		monoData := readMP3(t, "task_support/task_mono.mp3")
		hotData := readMP3(t, "task_support/hot.mp3")

		// Stereo parity: independently convert the float stream with the
		// integer rule and compare every delivered sample against the original
		// Decoder reading the same bytes.
		{
			oldDec, err := NewDecoder(bytes.NewReader(stereoData))
			c.Check(err == nil, "NewDecoder(stereo): %v", err)
			if err == nil {
				pcm, err := io.ReadAll(oldDec)
				c.Check(err == nil && len(pcm) > 0, "read stereo PCM: %v len=%d", err, len(pcm))

				fd, ferr := NewFloatDecoder(bytes.NewReader(stereoData))
				c.Check(ferr == nil, "NewFloatDecoder(stereo): %v", ferr)
				c.Check(fd != nil && fd.SampleRate() == oldDec.SampleRate(), "stereo sample rate %v want %d", ferr, oldDec.SampleRate())

				l := make([]float32, 17)
				r := make([]float32, 17)
				total := 0
				bad := ""
				var want [2]uint64
				for {
					n, err := fd.ReadPlanar(l, r)
					for i := 0; i < n; i++ {
						for ch, x := range []float32{l[i], r[i]} {
							if math.IsNaN(float64(x)) || math.IsInf(float64(x), 0) {
								bad = "non-finite sample"
							}
							if got, wantV := pcmSampleAt(pcm, total+i, ch), intRule(x); got != wantV && bad == "" {
								bad = "sample mismatch"
								t.Logf("stereo sample %d ch %d: pcm %d, float->int %d, x=%v", total+i, ch, got, wantV, x)
							}
							if math.Abs(float64(x)) > 1 {
								want[ch]++
							}
						}
					}
					total += n
					if err == io.EOF {
						break
					}
					c.Check(err == nil, "stereo ReadPlanar: %v", err)
					c.Check(n > 0, "stereo no progress")
					if err != nil {
						break
					}
				}
				c.Check(bad == "", "stereo parity: %s", bad)
				c.Check(total*4 == len(pcm), "stereo delivered %d samples, original %d bytes", total, len(pcm))
				c.Check(fd.Overloads() == want, "stereo overloads %v want %v", fd.Overloads(), want)
			}
		}

		// Mono: left and right must be identical, both must match the
		// duplicated integer output, and both overload counters must agree.
		{
			oldDec, err := NewDecoder(bytes.NewReader(monoData))
			if err != nil {
				t.Logf("NewDecoder(mono) failed: %v", err)
			}
			pcm, _ := io.ReadAll(oldDec)
			c.Check(err == nil && len(pcm) > 0, "read mono PCM: %v len=%d", err, len(pcm))

			fd, ferr := NewFloatDecoder(bytes.NewReader(monoData))
			c.Check(ferr == nil, "NewFloatDecoder(mono): %v", ferr)
			if ferr == nil {
				l, r := decodePlanar(t, fd, 13)
				c.Check(len(l) > 0 && len(l) == len(r), "mono lengths %d/%d", len(l), len(r))
				c.Check(len(l)*4 == len(pcm), "mono delivered %d samples, original %d bytes", len(l), len(pcm))

				bad := ""
				badMono := ""
				var want [2]uint64
				for i := range l {
					if l[i] != r[i] && badMono == "" {
						badMono = "left and right differ"
						t.Logf("mono sample %d: L=%v R=%v", i, l[i], r[i])
					}
					for ch, x := range []float32{l[i], r[i]} {
						if math.IsNaN(float64(x)) || math.IsInf(float64(x), 0) {
							bad = "non-finite sample"
						}
						if got, wantV := pcmSampleAt(pcm, i, ch), intRule(x); got != wantV && bad == "" {
							bad = "sample mismatch"
							t.Logf("mono sample %d ch %d: pcm %d, float->int %d, x=%v", i, ch, got, wantV, x)
						}
						if math.Abs(float64(x)) > 1 {
							want[ch]++
						}
					}
				}
				c.Check(bad == "", "mono parity: %s", bad)
				c.Check(badMono == "", "mono channels: %s", badMono)
				c.Check(fd.Overloads() == want, "mono overloads %v want %v", fd.Overloads(), want)
				c.Check(fd.Overloads()[0] == fd.Overloads()[1], "mono overload counters differ: %v", fd.Overloads())
			}
		}

		// Very short output buffers must reproduce the same sample stream as
		// one large read, without losing or duplicating samples.
		{
			canon, err := NewFloatDecoder(bytes.NewReader(stereoData))
			c.Check(err == nil, "canonical decoder: %v", err)
			canonL, canonR := decodePlanar(t, canon, 1152)

			for _, size := range []int{1, 2, 5, 17, 63, 999} {
				d, err := NewFloatDecoder(bytes.NewReader(stereoData))
				c.Check(err == nil, "tiny buffer decoder %d: %v", size, err)
				if err != nil {
					continue
				}
				l, r := decodePlanar(t, d, size)
				c.Check(len(l) == len(canonL) && len(r) == len(canonR), "tiny buffer %d lengths %d/%d want %d/%d", size, len(l), len(r), len(canonL), len(canonR))
				same := len(l) == len(canonL) && len(r) == len(canonR)
				if same {
					for i := range l {
						if l[i] != canonL[i] || r[i] != canonR[i] {
							same = false
							t.Logf("tiny buffer %d differs at sample %d", size, i)
							break
						}
					}
				}
				c.Check(same, "tiny buffer %d stream differs", size)
				c.Check(d.Overloads() == canon.Overloads(), "tiny buffer %d overloads %v want %v", size, d.Overloads(), canon.Overloads())
			}
		}

		// Unequal output slots must fail without consuming anything, and a
		// zero-length read must not advance either.
		{
			canon, err := NewFloatDecoder(bytes.NewReader(stereoData))
			c.Check(err == nil, "contract canonical decoder: %v", err)
			canonL, canonR := decodePlanar(t, canon, 1152)

			d, err := NewFloatDecoder(bytes.NewReader(stereoData))
			c.Check(err == nil, "contract decoder: %v", err)
			n, rerr := d.ReadPlanar(make([]float32, 4), make([]float32, 5))
			c.Check(rerr != nil, "unequal slots should error, got n=%d err=%v", n, rerr)
			c.Check(n == 0, "unequal slots consumed %d samples", n)
			n, rerr = d.ReadPlanar(nil, nil)
			c.Check(n == 0 && rerr == nil, "zero-length read = (%d, %v), want (0, nil)", n, rerr)
			c.Check(d.Overloads() == [2]uint64{}, "failed/empty reads counted overloads: %v", d.Overloads())

			l, r := decodePlanar(t, d, 1152)
			same := len(l) == len(canonL) && len(r) == len(canonR)
			if same {
				for i := range l {
					if l[i] != canonL[i] || r[i] != canonR[i] {
						same = false
						break
					}
				}
			}
			c.Check(same, "decoder state advanced across failed/empty reads")
		}

		// Hot file: the float path must expose pre-clip overload peaks that the
		// integer rule collapses to +/-32767. This is the distinction the
		// correction stage relies on.
		{
			oldDec, err := NewDecoder(bytes.NewReader(hotData))
			c.Check(err == nil, "NewDecoder(hot): %v", err)
			pcm, _ := io.ReadAll(oldDec)
			c.Check(len(pcm) > 0, "hot PCM length %d", len(pcm))

			fd, ferr := NewFloatDecoder(bytes.NewReader(hotData))
			c.Check(ferr == nil, "NewFloatDecoder(hot): %v", ferr)
			if ferr == nil {
				l, r := decodePlanar(t, fd, 17)
				c.Check(len(l)*4 == len(pcm), "hot delivered %d samples, original %d bytes", len(l), len(pcm))

				peak := float32(0)
				var want [2]uint64
				overloadSaturated := true
				pcmPeak := 0
				bad := ""
				for i := range l {
					for ch, x := range []float32{l[i], r[i]} {
						if math.IsNaN(float64(x)) || math.IsInf(float64(x), 0) {
							bad = "non-finite sample"
						}
						if a := float32(math.Abs(float64(x))); a > peak {
							peak = a
						}
						if got, wantV := pcmSampleAt(pcm, i, ch), intRule(x); got != wantV && bad == "" {
							bad = "sample mismatch"
						}
						if p := int(math.Abs(float64(pcmSampleAt(pcm, i, ch)))); p > pcmPeak {
							pcmPeak = p
						}
						if math.Abs(float64(x)) > 1 {
							want[ch]++
							// Everything the integer path collapsed was driven
							// past full scale and saturated to +/-32767.
							if v := intRule(x); v != 32767 && v != -32767 {
								overloadSaturated = false
							}
						}
					}
				}
				// The integer stream's peak is the post-clip ceiling (32767 in
				// full-scale terms). The float peak must sit beyond it, which is
				// the pre/post clip distinction the correction stage relies on.
				c.Check(bad == "", "hot parity: %s", bad)
				c.Check(peak > 1.6, "hot peak %v, want overload evidence", peak)
				c.Check(want[0] > 0 && want[1] > 0, "hot overload samples per channel %v", want)
				c.Check(overloadSaturated, "overload samples did not saturate the integer rule")
				c.Check(pcmPeak == 32767, "integer PCM peak %d, want post-clip ceiling", pcmPeak)
				c.Check(float64(peak) > float64(pcmPeak)/32767, "float peak %v does not exceed integer post-clip ceiling", peak)
				c.Check(fd.Overloads() == want, "hot overloads %v want %v", fd.Overloads(), want)
			}
		}

		// Short reads from the underlying reader must not change samples or
		// overload counts.
		{
			canon, err := NewFloatDecoder(bytes.NewReader(stereoData))
			c.Check(err == nil, "short-read canonical: %v", err)
			canonL, canonR := decodePlanar(t, canon, 17)

			for _, max := range []int{1, 2, 7, 64} {
				d, err := NewFloatDecoder(&shortReader{r: bytes.NewReader(stereoData), max: max})
				c.Check(err == nil, "short reader %d: %v", max, err)
				if err != nil {
					continue
				}
				l, r := decodePlanar(t, d, 17)
				same := len(l) == len(canonL) && len(r) == len(canonR)
				if same {
					for i := range l {
						if l[i] != canonL[i] || r[i] != canonR[i] {
							same = false
							break
						}
					}
				}
				c.Check(same, "short reader %d changed samples", max)
				c.Check(d.Overloads() == canon.Overloads(), "short reader %d overloads %v want %v", max, d.Overloads(), canon.Overloads())
			}
		}

		// Sequential-only input (no io.Seeker) must work.
		{
			rd := struct{ io.Reader }{bytes.NewReader(stereoData)}
			_, err := NewFloatDecoder(rd)
			c.Check(err == nil, "NewFloatDecoder(non-seeker): %v", err)
		}

		// Input errors must follow the original decoder's semantics.
		{
			boom := errors.New("boom")
			failing := &failReader{err: boom}

			_, oldErr := NewDecoder(failing)
			_, newErr := NewFloatDecoder(&failReader{err: boom})
			c.Check(oldErr == boom, "NewDecoder error = %v, want boom", oldErr)
			c.Check(newErr == oldErr, "NewFloatDecoder error = %v, want %v", newErr, oldErr)

			emptyOld, oldErr := NewDecoder(bytes.NewReader(nil))
			emptyNew, newErr := NewFloatDecoder(bytes.NewReader(nil))
			c.Check(emptyOld == nil && emptyNew == nil, "empty input decoders: %v/%v", emptyOld, emptyNew)
			c.Check(oldErr == newErr, "empty input errors %v vs %v", oldErr, newErr)

			garbage := []byte("not an mp3 stream")
			_, oldErr = NewDecoder(bytes.NewReader(garbage))
			_, newErr = NewFloatDecoder(bytes.NewReader(garbage))
			c.Check(oldErr == newErr, "garbage input errors %v vs %v", oldErr, newErr)
		}
	})
}

// shortReader returns at most max bytes per Read, exercising short underlying
// reads.
type shortReader struct {
	r   io.Reader
	max int
}

func (s *shortReader) Read(p []byte) (int, error) {
	if len(p) > s.max {
		p = p[:s.max]
	}
	return s.r.Read(p)
}

// failReader always fails with err.
type failReader struct {
	err error
}

func (f *failReader) Read(p []byte) (int, error) {
	return 0, f.err
}
