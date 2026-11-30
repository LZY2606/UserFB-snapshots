package mp3

import (
	"bytes"
	"encoding/base64"
	"io"
	"math"
	"os"
	"testing"

	"github.com/hajimehoshi/go-mp3/task_support/taskcheck"
)

// decodeFixture decodes an embedded base64 MP3 fixture. Decoding happens at
// package init so a malformed literal fails loudly instead of being silently
// skipped.
func decodeFixture(s string) []byte {
	b, err := base64.StdEncoding.DecodeString(s)
	if err != nil {
		panic(err)
	}
	return b
}

var monoFixtureMP3 = decodeFixture(
	"SUQzBAAAAAAAI1RTU0UAAAAPAAADTGF2ZjYyLjEyLjEwMgAAAAAAAAAAAAAA//swxAAAB4A1NnWB" +
		"gAEOk+p3MtADBdkgANKTOcDHX+X0NEDtg7QA0E12trDrvZ25b/xunAAAAAAAAEICYPg+D74IAhrB" +
		"8/lAxKe/lPP8p5/oAAAscAYDAgDAgAAAAAZEM7VBWbiAoMdphrjZGhs/3DbcYt214OkEJ8Rkkh7f" +
		"j2MS6Xf8nD2HsYl3/0VJJLR//MQoqCowBwA7MAeA//syxAODyFghEB3wAAEEhKGBz+xIOzAnALkw" +
		"BACeMBHA4DLaVgMyPYVHMK4BuTBSAOcwJMC8MCpApDAuQIowDEAqgafh0Fnfd6/V/Jf//Wu0wCBT" +
		"GA0M1nk2tCjCBQ1EzYJnLM0xDUzCDgSg+/BN7iTbng23ZM/OS6DvxinsAn8KM4q5/ovfkqO/N3du" +
		"mz9H+5cAAPIGi2sDDQ4w4f/7MsQFggfAHxlN+yJBLwUiwrxgANMdODPoMwrxvjUM4cNOsbQwngbT" +
		"XMAgZuqHV+awbJpaHF0dbXK0aJP9f0d5T0b+hX/7KEwjAAAgMFYE4wOwwTDFGbONnDw3oDzjIEFg" +
		"MQgHQwQAljCEB2MIAHIwEAHGCSCG5ffByYEBBYOOeIAiCEH6cTvB/o7gx+u3+77/6K0CaSSQCSiF" +
		"Lon/+zLEBIAIoE1WuYSAAAAANIOAAAR/f8ng19AK+3/P4O9Gv8NitXP20GLKof/0CCCEidl3g+DQ" +
		"VdgRwICoKkeA3g+PEQV8o4EAG8ShKo99H51MQU1FMy4xMDBVVVVVVVVVVVVVVVVVVVVVVVVVVVVV" +
		"VVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVVV")

var stereoFixtureMP3 = decodeFixture(
	"SUQzBAAAAAAAI1RTU0UAAAAPAAADTGF2ZjYyLjEyLjEwMgAAAAAAAAAAAAAA//sgRAAAAKEA2O0E" +
		"AAwToAsqoIABwvQdThmhAABXhGsDMCAAAACQAsoAAAAz4IAgGInD/8Th/ggCAXkAAAAAeHtAAGHv" +
		"z9wA7//MPZ0dEm6JxkjcjUuUhZVCfl3y6mwVwkey0ScbUE7eg9jZgaFNfEUXlpqbn31nZVVArAAA" +
		"lUfdkP/7IkQEBzCrBtJHaAAMGWDqBO4AAUIYG0iDbYBwXQQoIB2kJyMzQzggUrq21mHq8tshEAKA" +
		"Ddms6SxoaBIfFxEYZBBZ1fMOU0aeKIAcSDSNNQJPUsDdwKyWOCfCAHAMoDZhAahgVjTa0ZIdy0mV" +
		"WD7tYDEwBA8DAMYJAgY9SEd83iZ9//siRAgAAOkGygV0AAgboQrOrAABQwQrYhjxAABdBGsDMCAA" +
		"kGYziKLBO1+G25rrl62oCc2AAAAAZ9ZwmhOsPJShrGaUD8QhrlLbp5JQZzwB1w+v48OX/x/muLYd" +
		"hk53HKspd9O3gaw5E1Dxma5J3EpJ0Znv3LEtYk5jBipYVAkKibX/+yBkAw/wsglDhyRgAA4ACNng" +
		"AAEAAAGkAAAAIAAANIAAAARUKHVWclLYoQKCqn+Iuo8IlAAcA4AFHv9xZf//PfoqTEFNRTMuMTAw" +
		"qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq")

// intFromFloat independently applies the decoder's existing integer rule to a
// float sample: scale by 32767, truncate, then clamp to [-32767, 32767].
func intFromFloat(x float32) int16 {
	v := int(x * 32767)
	if v > 32767 {
		v = 32767
	}
	if v < -32767 {
		v = -32767
	}
	return int16(v)
}

// readAllPlanar drains a FloatDecoder in small chunks and returns the planar
// samples along with the observed per-call counts.
func readAllPlanar(t *testing.T, d *FloatDecoder, chunk int) (left, right []float32, counts []int) {
	t.Helper()
	lbuf := make([]float32, chunk)
	rbuf := make([]float32, chunk)
	for {
		n, err := d.ReadPlanar(lbuf, rbuf)
		counts = append(counts, n)
		left = append(left, lbuf[:n]...)
		right = append(right, rbuf[:n]...)
		if err == io.EOF {
			return left, right, counts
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
		// --- Integer/float parity on the fixed tone fixture ---
		tone, err := os.ReadFile("task_support/tone.mp3")
		c.Check(err == nil, "read tone fixture: %v", err)
		if err != nil {
			return
		}
		old, err := NewDecoder(bytes.NewReader(tone))
		c.Check(err == nil, "NewDecoder(tone): %v", err)
		if err != nil {
			return
		}
		pcm, err := io.ReadAll(old)
		c.Check(err == nil, "read integer PCM: %v", err)
		if err != nil {
			return
		}
		d, err := NewFloatDecoder(bytes.NewReader(tone))
		c.Check(err == nil, "NewFloatDecoder(tone): %v", err)
		if err != nil {
			return
		}
		c.Check(d.SampleRate() == old.SampleRate(), "sample rate: float %d vs int %d", d.SampleRate(), old.SampleRate())

		left, right, counts := readAllPlanar(t, d, 13)
		c.Check(len(counts) > 1, "expected multiple short reads, got %d calls", len(counts))
		c.Check(len(left) == len(pcm)/4, "sample count: float %d vs int %d", len(left), len(pcm)/4)
		c.Check(len(right) == len(left), "left/right length mismatch: %d vs %d", len(left), len(right))

		mismatch := -1
		for i := 0; i < len(left) && len(left) == len(pcm)/4; i++ {
			for ch, x := range []float32{left[i], right[i]} {
				want := int16(pcm[i*4+ch*2]) | int16(pcm[i*4+ch*2+1])<<8
				if intFromFloat(x) != want {
					mismatch = i
					break
				}
			}
			if mismatch >= 0 {
				break
			}
		}
		c.Check(mismatch < 0, "float samples disagree with integer PCM at frame sample %d", mismatch)

		// --- Mono source, identical channels, chunked delivery ---
		mono, err := NewFloatDecoder(bytes.NewReader(monoFixtureMP3))
		c.Check(err == nil, "NewFloatDecoder(mono): %v", err)
		if err == nil {
			ml, mr, mcounts := readAllPlanar(t, mono, 7)
			c.Check(len(ml) > 0, "mono produced no samples")
			same := len(ml) == len(mr)
			for i := 0; i < len(ml) && i < len(mr); i++ {
				if ml[i] != mr[i] {
					same = false
					break
				}
			}
			c.Check(same, "mono source left/right differ")
			c.Check(len(mcounts) > 1, "mono expected short reads, got %d calls", len(mcounts))
			// Independent integer conversion parity for mono as well.
			mi, err := NewDecoder(bytes.NewReader(monoFixtureMP3))
			c.Check(err == nil, "NewDecoder(mono): %v", err)
			if err == nil {
				mpcm, _ := io.ReadAll(mi)
				c.Check(len(ml) == len(mpcm)/4, "mono count: %d vs %d", len(ml), len(mpcm)/4)
				bad := -1
				for i := 0; i < len(ml) && i < len(mpcm)/4; i++ {
					want := int16(mpcm[i*4]) | int16(mpcm[i*4+1])<<8
					if intFromFloat(ml[i]) != want {
						bad = i
						break
					}
				}
				c.Check(bad < 0, "mono float disagrees with integer at %d", bad)
			}
		}

		// --- Stereo source: distinct channels preserved ---
		ster, err := NewFloatDecoder(bytes.NewReader(stereoFixtureMP3))
		c.Check(err == nil, "NewFloatDecoder(stereo): %v", err)
		if err == nil {
			sl, sr, _ := readAllPlanar(t, ster, 5)
			c.Check(len(sl) > 0, "stereo produced no samples")
			distinct := 0
			for i := 0; i < len(sl); i++ {
				if sl[i] != sr[i] {
					distinct++
				}
			}
			c.Check(distinct > 0, "stereo source channels are identical")
		}

		// --- Tiny buffer, partial frame continuation ---
		tiny, err := NewFloatDecoder(bytes.NewReader(tone))
		c.Check(err == nil, "NewFloatDecoder(tone, tiny): %v", err)
		if err == nil {
			tl, tr, tc := readAllPlanar(t, tiny, 1)
			c.Check(len(tl) == len(left), "tiny-buffer total: %d vs %d", len(tl), len(left))
			c.Check(len(tr) == len(right), "tiny-buffer right total: %d vs %d", len(tr), len(right))
			bad := -1
			for i := 0; i < len(tl) && i < len(left); i++ {
				if tl[i] != left[i] || tr[i] != right[i] {
					bad = i
					break
				}
			}
			c.Check(bad < 0, "tiny-buffer output diverges at %d", bad)
			sum := 0
			for _, n := range tc {
				sum += n
			}
			c.Check(sum == len(tl), "tiny-buffer counts sum %d vs samples %d", sum, len(tl))
		}

		// --- Buffer-length validation consumes nothing ---
		vd, err := NewFloatDecoder(bytes.NewReader(tone))
		c.Check(err == nil, "NewFloatDecoder(tone, validate): %v", err)
		if err == nil {
			l8 := make([]float32, 8)
			r9 := make([]float32, 9)
			n, err := vd.ReadPlanar(l8, r9)
			c.Check(n == 0 && err == ErrPlanarBufferMismatch, "mismatched buffers: n=%d err=%v", n, err)
			c.Check(vd.Overloads() == [2]uint64{}, "mismatched buffers advanced overloads: %v", vd.Overloads())
			// A valid read after the rejected one must yield the very first sample.
			n, err = vd.ReadPlanar(l8, l8)
			c.Check(err == nil && n == 8, "read after mismatch: n=%d err=%v", n, err)
			if n == 8 {
				c.Check(l8[0] == left[0], "read after mismatch skipped samples: %v vs %v", l8[0], left[0])
			}
			// Zero-length read advances nothing.
			before := vd.Overloads()
			n, err = vd.ReadPlanar(nil, nil)
			c.Check(n == 0 && err == nil, "zero-length read: n=%d err=%v", n, err)
			c.Check(vd.Overloads() == before, "zero-length read changed overloads")
			n, err = vd.ReadPlanar(l8, l8)
			c.Check(err == nil && n == 8, "read after zero-length: n=%d err=%v", n, err)
			if n == 8 {
				c.Check(l8[0] == left[8], "zero-length read disturbed position: %v vs %v", l8[0], left[8])
			}
		}

		// --- Overload clipping evidence on the hot fixture ---
		hot, err := os.ReadFile("task_support/hot.mp3")
		c.Check(err == nil, "read hot fixture: %v", err)
		if err != nil {
			return
		}
		hotInt, err := NewDecoder(bytes.NewReader(hot))
		c.Check(err == nil, "NewDecoder(hot): %v", err)
		if err != nil {
			return
		}
		hotPCM, err := io.ReadAll(hotInt)
		c.Check(err == nil, "read hot integer PCM: %v", err)
		if err != nil {
			return
		}
		hd, err := NewFloatDecoder(bytes.NewReader(hot))
		c.Check(err == nil, "NewFloatDecoder(hot): %v", err)
		if err != nil {
			return
		}

		var wantOverloads [2]uint64
		var peak float32
		var peakSigned float32
		clippedBefore := 0
		peakSample := -1
		peakSampleByte := int16(0)
		total := 0
		lbuf := make([]float32, 17)
		rbuf := make([]float32, 17)
		hotBad := -1
		for {
			n, err := hd.ReadPlanar(lbuf, rbuf)
			for i := 0; i < n; i++ {
				for ch, x := range []float32{lbuf[i], rbuf[i]} {
					ax := float32(math.Abs(float64(x)))
					if ax > peak {
						peak = ax
						peakSigned = x
						peakSample = total + i
						peakSampleByte = intFromFloat(x)
					}
					// Independent integer parity with the old decoder.
					want := int16(hotPCM[(total+i)*4+ch*2]) | int16(hotPCM[(total+i)*4+ch*2+1])<<8
					if intFromFloat(x) != want {
						hotBad = total + i
					}
					// A pre-clip peak that the integer decoder would have
					// clamped must show up as |x| > 1 here.
					if ax > 1 {
						wantOverloads[ch]++
						if int16(want) == 32767 || int16(want) == -32767 {
							clippedBefore++
						}
					}
				}
			}
			total += n
			if err == io.EOF {
				break
			}
			c.Check(err == nil, "hot ReadPlanar: %v", err)
			if err != nil {
				break
			}
			c.Check(n > 0, "hot ReadPlanar made no progress")
			if n == 0 {
				break
			}
		}
		c.Check(hotBad < 0, "hot float disagrees with integer PCM at %d", hotBad)
		c.Check(total*4 == len(hotPCM), "hot total samples %d vs pcm %d", total*4, len(hotPCM))
		c.Check(hd.Overloads() == wantOverloads, "overloads: reported %v want %v", hd.Overloads(), wantOverloads)
		c.Check(wantOverloads[0] > 0 && wantOverloads[1] > 0, "missing per-channel overloads: %v", wantOverloads)
		c.Check(clippedBefore > 0, "no sample above full scale that the integer rule would clip")
		// The float synthesizer must resolve a peak beyond the integer ceiling:
		// the most extreme float sample maps to the clamped integer value while
		// the float value itself stays available.
		c.Check(peak > 1.0, "peak %f not above full scale", peak)
		c.Check(peakSample >= 0, "no peak sample recorded")
		if peakSample >= 0 {
			wantClamp := int16(32767)
			if peakSigned < 0 {
				wantClamp = -32767
			}
			c.Check(peakSampleByte == wantClamp, "peak sample %d byte %d is not clipped ceiling %d", peakSample, peakSampleByte, wantClamp)
			c.Check(math.Abs(float64(peakSigned))*32767 > 32767, "peak does not survive in float domain: %f", peakSigned)
		}
	})
}
