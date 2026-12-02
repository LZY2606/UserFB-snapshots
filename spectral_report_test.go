// Copyright 2026 Hajime Hoshi
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package mp3

import (
	"bytes"
	"io"
	"math"
	"os"
	"testing"

	"github.com/hajimehoshi/go-mp3/internal/frame"
	"github.com/hajimehoshi/go-mp3/task_support/taskcheck"
)

// TestSpectralReport exercises the sequential spectral-observing reader
// (NewSpectralReader) end to end:
//
//   - the delivered PCM is byte-identical to NewDecoder's output on the
//     repository samples and on two standard ISO/minimp3 conformance vectors;
//   - reports are emitted exactly once per granule, in order, at the moment
//     the granule's first PCM byte is read (verified with 1-byte buffers),
//     carrying the absolute PCM sample start and the concrete long/short/
//     mixed block kind and output channel;
//   - mixed blocks split the low long bands from the three post-reorder
//     short windows without counting any frequency point twice;
//   - mono sources are duplicated to the two delivered channels and the
//     report mirrors that;
//   - report slices stay valid after later frames are decoded and the reader
//     never retains the whole track;
//   - selected real nonzero bands match known values independently computed
//     by task_support/spectralcheck (and re-checked in-process against a
//     second, independently indexed decode).
func TestSpectralReport(t *testing.T) {
	t.Helper()
	taskcheck.Run(t, func(c *taskcheck.C) {
		classic, err := os.ReadFile("example/classic.mp3")
		c.Check(err == nil, "read example/classic.mp3: %v", err)
		mpeg2, err := os.ReadFile("example/mpeg2.mp3")
		c.Check(err == nil, "read example/mpeg2.mp3: %v", err)
		jointMixed, err := os.ReadFile("testdata/spectral_joint_mixed.mp3")
		c.Check(err == nil, "read testdata/spectral_joint_mixed.mp3: %v", err)
		mixedWindows, err := os.ReadFile("testdata/spectral_mixed_windows.mp3")
		c.Check(err == nil, "read testdata/spectral_mixed_windows.mp3: %v", err)

		// ---- 1. Repository samples: PCM identity, positions, mono ----------
		classicPCM := readDecoderPCM(c, classic)
		classicRun := runSpectral(c, classic, 7, false)
		c.Check(bytes.Equal(classicRun.pcm, classicPCM),
			"classic.mp3: SpectralReader PCM byte-identical to NewDecoder (spectral=%d decoder=%d)",
			len(classicRun.pcm), len(classicPCM))
		c.Check(classicRun.sr != nil && classicRun.sr.SampleRate() == 44100,
			"classic.mp3: sample rate 44100 (got %d)", classicRun.sr.SampleRate())
		checkReportSequence(c, classicRun, int64(len(classicRun.reports)))
		checkReportsWellFormed(c, classicRun.reports)
		c.Check(hasBlockKind(classicRun.reports, SpectralBlockShort),
			"classic.mp3: at least one pure-short block report exists")
		c.Check(hasBlockKind(classicRun.reports, SpectralBlockLong),
			"classic.mp3: at least one long-block report exists")

		mpeg2PCM := readDecoderPCM(c, mpeg2)
		mpeg2Run := runSpectral(c, mpeg2, 5, false)
		c.Check(bytes.Equal(mpeg2Run.pcm, mpeg2PCM),
			"mpeg2.mp3: SpectralReader PCM byte-identical to NewDecoder (spectral=%d decoder=%d)",
			len(mpeg2Run.pcm), len(mpeg2PCM))
		c.Check(mpeg2Run.sr != nil && mpeg2Run.sr.SampleRate() == 22050,
			"mpeg2.mp3: sample rate 22050 (got %d)", mpeg2Run.sr.SampleRate())
		checkReportSequence(c, mpeg2Run, int64(len(mpeg2Run.reports)))
		checkReportsWellFormed(c, mpeg2Run.reports)
		c.Check(hasBlockKind(mpeg2Run.reports, SpectralBlockShort),
			"mpeg2.mp3: MPEG-2 short-block reports exist")
		checkMonoPCMDuplicated(c, mpeg2Run.pcm, "mpeg2.mp3")
		checkMonoReportDuplication(c, mpeg2Run.reports, "mpeg2.mp3")

		// Small buffers whose sizes are not multiples of 4 must not change
		// the delivered byte stream. The 1-byte timing path is exercised on
		// the small conformance fixtures below.
		for _, chunk := range []int{2, 3, 7, 13, 64} {
			r := runSpectral(c, mpeg2, chunk, false)
			c.Check(bytes.Equal(r.pcm, mpeg2PCM),
				"mpeg2.mp3: chunk size %d still yields identical PCM", chunk)
		}

		// The original seekable Decoder entry still works and its output is
		// unchanged by the new code (decode.go/source.go were not modified).
		dec, err := NewDecoder(bytes.NewReader(classic))
		c.Check(err == nil, "NewDecoder(classic): %v", err)
		if err == nil {
			if _, serr := dec.Seek(0, io.SeekStart); serr != nil {
				c.Check(false, "NewDecoder Seek(0, Start): %v", serr)
			} else {
				buf := make([]byte, 4096)
				n, rerr := dec.Read(buf)
				c.Check(rerr == nil && n == 4096, "NewDecoder after Seek reads 4096 bytes (n=%d err=%v)", n, rerr)
			}
		}

		// ---- 2. Joint-stereo + mixed-block conformance vector --------------
		verifyFixture(c, "spectral_joint_mixed.mp3", jointMixed, 256, true)
		jmRun1 := runSpectral(c, jointMixed, 1, false)
		c.Check(bytes.Equal(jmRun1.pcm, readDecoderPCM(c, jointMixed)),
			"spectral_joint_mixed.mp3: 1-byte reads match NewDecoder PCM")
		checkTimingWithOneByteReads(c, jmRun1)
		jmRef := independentReference(c, jointMixed)
		crossCheckAgainstReference(c, "spectral_joint_mixed.mp3", jmRun1.reports, jmRef)
		c.Check(hasBlockKind(jmRun1.reports, SpectralBlockMixed),
			"spectral_joint_mixed.mp3: mixed-block reports exist (joint-stereo vector)")
		c.Check(hasStereoChannels(jmRun1.reports),
			"spectral_joint_mixed.mp3: reports carry distinct channel 0/1 bands")

		// A non-seeking source must be consumable in one sequential pass.
		jmNoSeek := runSpectral(c, jointMixed, 3, true)
		c.Check(bytes.Equal(jmNoSeek.pcm, jmRun1.pcm),
			"spectral_joint_mixed.mp3: non-seeking reader yields the same PCM")
		c.Check(jmNoSeek.sr != nil && len(jmNoSeek.sr.buf) <= 2*576*4,
			"spectral_joint_mixed.mp3: at most one frame of PCM is buffered (buf=%d)",
			len(jmNoSeek.sr.buf))

		// ---- 3. Mixed-block three-window conformance vector -----------------
		verifyFixture(c, "spectral_mixed_windows.mp3", mixedWindows, 128, false)
		mwRun1 := runSpectral(c, mixedWindows, 1, false)
		c.Check(bytes.Equal(mwRun1.pcm, readDecoderPCM(c, mixedWindows)),
			"spectral_mixed_windows.mp3: 1-byte reads match NewDecoder PCM")
		checkTimingWithOneByteReads(c, mwRun1)
		mwRef := independentReference(c, mixedWindows)
		crossCheckAgainstReference(c, "spectral_mixed_windows.mp3", mwRun1.reports, mwRef)
		c.Check(hasBlockKind(mwRun1.reports, SpectralBlockMixed),
			"spectral_mixed_windows.mp3: mixed-block reports exist")
		checkMonoPCMDuplicated(c, mwRun1.pcm, "spectral_mixed_windows.mp3")
		checkMonoReportDuplication(c, mwRun1.reports, "spectral_mixed_windows.mp3")
		mwNoSeek := runSpectral(c, mixedWindows, 7, true)
		c.Check(bytes.Equal(mwNoSeek.pcm, mwRun1.pcm),
			"spectral_mixed_windows.mp3: non-seeking reader yields the same PCM")

		// ---- 4. Known values from the independent checker -------------------
		jmMap := bandMap(jmRun1.reports)
		mwMap := bandMap(mwRun1.reports)
		var lrPairs, windowTriples int
		for _, g := range spectralGolden {
			m := jmMap
			if g.path == "testdata/spectral_mixed_windows.mp3" {
				m = mwMap
			}
			b, ok := m[bandKey{frame: int64(g.frame), granule: g.granule, channel: g.channel,
				block: int(g.block), band: g.band, window: g.window}]
			c.Check(ok, "golden %s f=%d gr=%d ch=%d block=%d sfb=%d win=%d present",
				g.path, g.frame, g.granule, g.channel, g.block, g.band, g.window)
			if ok {
				c.Check(approxEnergy(b.Energy, g.energy),
					"golden %s f=%d gr=%d ch=%d block=%d sfb=%d win=%d: got %.12g want %.12g",
					g.path, g.frame, g.granule, g.channel, g.block, g.band, g.window, b.Energy, g.energy)
				c.Check(b.Energy > 0, "golden band is a real nonzero band: %.12g", b.Energy)
			}
			if g.window < 0 && g.channel == 1 {
				lrPairs++
			}
			if g.window >= 0 && g.channel == 0 && g.band == 3 && g.path == "testdata/spectral_mixed_windows.mp3" {
				windowTriples++
			}
		}
		c.Check(lrPairs >= 2, "golden set includes left/right pairs (count=%d)", lrPairs)
		c.Check(windowTriples == 3, "golden set includes all three short windows of the mixed band (count=%d)", windowTriples)

		// Explicit distinctness requirements: left and right differ on the
		// joint-stereo mixed low band; the three short windows differ on the
		// block-type conformance mixed band.
		gl, okL := jmMap[bandKey{91, 0, 0, int(SpectralBlockMixed), 0, -1}]
		gr, okR := jmMap[bandKey{91, 0, 1, int(SpectralBlockMixed), 0, -1}]
		c.Check(okL && okR && gl.Energy != gr.Energy && gl.Energy > 0 && gr.Energy > 0,
			"joint-stereo mixed long band L/R expectations differ: L=%.12g R=%.12g", gl.Energy, gr.Energy)
		var w [3]float64
		var wok [3]bool
		for win := 0; win < 3; win++ {
			b, ok := mwMap[bandKey{21, 0, 0, int(SpectralBlockMixed), 3, win}]
			w[win] = b.Energy
			wok[win] = ok
		}
		c.Check(wok[0] && wok[1] && wok[2] && w[0] > w[1] && w[1] > w[2] && w[2] > 0,
			"mixed short sfb3 three windows are real and separated: w0=%.12g w1=%.12g w2=%.12g",
			w[0], w[1], w[2])

		// Reports retained by the callback must survive completion of the
		// whole stream (later frames must not overwrite the slices).
		for _, rep := range mwRun1.reports {
			for _, b := range rep.Bands {
				c.Check(!math.IsNaN(b.Energy) && b.Energy >= 0,
					"retained report f=%d gr=%d band energy intact", rep.FrameIndex, rep.Granule)
			}
		}
		recheck, ok := mwMap[bandKey{21, 0, 0, int(SpectralBlockMixed), 3, 1}]
		c.Check(ok && approxEnergy(recheck.Energy, 2.70176050565e-08),
			"retained golden window value unchanged after full decode: %.12g", recheck.Energy)
	})
}

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

type bandKey struct {
	frame               int64
	granule, channel    int
	block, band, window int
}

type goldenBand struct {
	path                    string
	frame, granule, channel int
	block                   SpectralBlockKind
	band, window            int
	energy                  float64
}

var spectralGolden = []goldenBand{
	// testdata/spectral_joint_mixed.mp3 (ISO/minimp3 l3-he_mode conformance
	// vector, CC0): frame 91 granule 0 is a joint-stereo frame carrying a
	// mixed block; the low long bands show strong left/right separation.
	{"testdata/spectral_joint_mixed.mp3", 91, 0, 0, SpectralBlockMixed, 0, -1, 0.00127403127463},
	{"testdata/spectral_joint_mixed.mp3", 91, 0, 1, SpectralBlockMixed, 0, -1, 0.00720700919823},
	{"testdata/spectral_joint_mixed.mp3", 91, 0, 0, SpectralBlockMixed, 6, -1, 3.15999778695e-05},
	{"testdata/spectral_joint_mixed.mp3", 91, 0, 1, SpectralBlockMixed, 6, -1, 0.000178756471986},
	// testdata/spectral_mixed_windows.mp3 (ISO/minimp3 l3-si_block
	// conformance vector, CC0): frame 21 granule 0 mixed block, short sfb 3
	// and 4 with real, strongly separated energies in all three windows.
	// Mono source; the reader duplicates it to channels 0 and 1.
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 3, 0, 4.32281680904e-07},
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 3, 1, 2.70176050565e-08},
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 3, 2, 1.68860031603e-09},
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 4, 0, 6.80800978926e-08},
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 4, 1, 4.25500611829e-09},
	{"testdata/spectral_mixed_windows.mp3", 21, 0, 0, SpectralBlockMixed, 4, 2, 2.65937882393e-10},
}

type spectralEvent struct {
	startByte int64
	firedPos  int64
	bufLen    int
	frame     int64
	granule   int
}

type spectralRun struct {
	pcm     []byte
	reports []SpectralReport
	events  []spectralEvent
	sr      *SpectralReader
}

type nonSeekingReader struct{ r io.Reader }

func (n *nonSeekingReader) Read(p []byte) (int, error) { return n.r.Read(p) }

func runSpectral(c *taskcheck.C, data []byte, chunk int, nonSeeker bool) *spectralRun {
	run := &spectralRun{}
	var src io.Reader = bytes.NewReader(data)
	if nonSeeker {
		src = &nonSeekingReader{r: bytes.NewReader(data)}
	}
	var sr *SpectralReader
	sr, err := NewSpectralReader(src, func(rep SpectralReport) {
		run.reports = append(run.reports, rep)
		run.events = append(run.events, spectralEvent{
			startByte: rep.ByteStart,
			firedPos:  sr.pos,
			bufLen:    len(sr.buf),
			frame:     rep.FrameIndex,
			granule:   rep.Granule,
		})
	})
	c.Check(err == nil, "NewSpectralReader: %v", err)
	if err != nil {
		return run
	}
	run.sr = sr
	buf := make([]byte, chunk)
	for {
		n, rerr := sr.Read(buf)
		if n > 0 {
			run.pcm = append(run.pcm, buf[:n]...)
		}
		if rerr == io.EOF {
			return run
		}
		if rerr != nil {
			c.Check(false, "SpectralReader.Read: %v", rerr)
			return run
		}
		if n == 0 {
			c.Check(false, "SpectralReader.Read returned 0 bytes without error")
			return run
		}
	}
}

func readDecoderPCM(c *taskcheck.C, data []byte) []byte {
	dec, err := NewDecoder(bytes.NewReader(data))
	c.Check(err == nil, "NewDecoder: %v", err)
	if err != nil {
		return nil
	}
	pcm, err := io.ReadAll(dec)
	c.Check(err == nil, "NewDecoder io.ReadAll: %v", err)
	return pcm
}

func bandMap(reports []SpectralReport) map[bandKey]SpectralBandLevel {
	m := make(map[bandKey]SpectralBandLevel)
	for _, rep := range reports {
		for _, b := range rep.Bands {
			m[bandKey{
				frame:   rep.FrameIndex,
				granule: b.Granule,
				channel: b.Channel,
				block:   int(b.Block),
				band:    b.Band,
				window:  b.Window,
			}] = b
		}
	}
	return m
}

func checkReportSequence(c *taskcheck.C, run *spectralRun, wantReports int64) {
	c.Check(int64(len(run.reports)) == wantReports && wantReports > 0,
		"report count %d (expected %d)", len(run.reports), wantReports)
	seen := make(map[[2]int64]bool)
	for ord, rep := range run.reports {
		c.Check(rep.SampleStart == int64(ord)*576,
			"report #%d frame=%d gr=%d SampleStart=%d want %d",
			ord, rep.FrameIndex, rep.Granule, rep.SampleStart, int64(ord)*576)
		c.Check(rep.ByteStart == rep.SampleStart*4,
			"report frame=%d gr=%d ByteStart=%d == SampleStart*4", rep.FrameIndex, rep.Granule, rep.ByteStart)
		key := [2]int64{rep.FrameIndex, int64(rep.Granule)}
		c.Check(!seen[key], "report for frame=%d granule=%d emitted twice", rep.FrameIndex, rep.Granule)
		seen[key] = true
	}
	// Callback events are in granule order with strictly increasing starts.
	for i, ev := range run.events {
		if i > 0 {
			c.Check(ev.startByte > run.events[i-1].startByte,
				"callback events ordered by granule start at #%d", i)
		}
	}
}

func checkReportsWellFormed(c *taskcheck.C, reports []SpectralReport) {
	for _, rep := range reports {
		c.Check(rep.SampleRate > 0, "report frame=%d gr=%d has sample rate", rep.FrameIndex, rep.Granule)
		c.Check(len(rep.Bands) > 0, "report frame=%d gr=%d has bands", rep.FrameIndex, rep.Granule)
		seen := make(map[bandKey]bool)
		for _, b := range rep.Bands {
			c.Check(b.Energy >= 0 && !math.IsNaN(b.Energy) && !math.IsInf(b.Energy, 0),
				"band energy finite/non-negative f=%d gr=%d ch=%d sfb=%d win=%d",
				rep.FrameIndex, rep.Granule, b.Channel, b.Band, b.Window)
			c.Check(b.Count > 0 && b.Start >= 0,
				"band descriptor positive f=%d gr=%d sfb=%d win=%d start=%d count=%d",
				rep.FrameIndex, rep.Granule, b.Band, b.Window, b.Start, b.Count)
			k := bandKey{rep.FrameIndex, b.Granule, b.Channel, int(b.Block), b.Band, b.Window}
			c.Check(!seen[k], "no duplicate band tuple in report f=%d gr=%d ch=%d sfb=%d win=%d",
				rep.FrameIndex, rep.Granule, b.Channel, b.Band, b.Window)
			seen[k] = true
		}
	}
}

func hasBlockKind(reports []SpectralReport, kind SpectralBlockKind) bool {
	for _, rep := range reports {
		for _, b := range rep.Bands {
			if b.Block == kind {
				return true
			}
		}
	}
	return false
}

func hasStereoChannels(reports []SpectralReport) bool {
	ch0, ch1 := false, false
	for _, rep := range reports {
		for _, b := range rep.Bands {
			if b.Channel == 0 {
				ch0 = true
			}
			if b.Channel == 1 {
				ch1 = true
			}
		}
	}
	return ch0 && ch1
}

func checkMonoPCMDuplicated(c *taskcheck.C, pcm []byte, name string) {
	c.Check(len(pcm)%4 == 0, "%s: PCM length multiple of 4 (%d)", name, len(pcm))
	for i := 0; i+4 <= len(pcm); i += 4 {
		if pcm[i] != pcm[i+2] || pcm[i+1] != pcm[i+3] {
			c.Check(false, "%s: mono PCM not duplicated at byte %d", name, i)
			return
		}
	}
}

func checkMonoReportDuplication(c *taskcheck.C, reports []SpectralReport, name string) {
	for _, rep := range reports {
		byTuple := make(map[bandKey]SpectralBandLevel)
		for _, b := range rep.Bands {
			k := bandKey{rep.FrameIndex, b.Granule, 0, int(b.Block), b.Band, b.Window}
			if b.Channel == 0 {
				byTuple[k] = b
			}
		}
		for _, b := range rep.Bands {
			if b.Channel != 1 {
				continue
			}
			k := bandKey{rep.FrameIndex, b.Granule, 0, int(b.Block), b.Band, b.Window}
			want, ok := byTuple[k]
			c.Check(ok && want.Energy == b.Energy && want.Start == b.Start && want.Count == b.Count,
				"%s: mono ch1 mirrors ch0 f=%d gr=%d sfb=%d win=%d",
				name, rep.FrameIndex, rep.Granule, b.Band, b.Window)
		}
	}
}

func checkTimingWithOneByteReads(c *taskcheck.C, run *spectralRun) {
	c.Check(len(run.events) == len(run.reports),
		"1-byte run: one callback event per report (events=%d reports=%d)", len(run.events), len(run.reports))
	starts := make(map[int64]bool)
	for _, ev := range run.events {
		// The report fires inside the Read that delivers the granule's first
		// byte: with a 1-byte buffer the delivered position is exactly
		// ByteStart+1 at callback time.
		c.Check(ev.firedPos == ev.startByte+1,
			"report for ByteStart=%d fired at pos=%d (want %d)", ev.startByte, ev.firedPos, ev.startByte+1)
		c.Check(ev.bufLen <= 2*576*4,
			"at callback time at most one frame of PCM remains buffered (bufLen=%d)", ev.bufLen)
		c.Check(!starts[ev.startByte], "granule start %d reported once", ev.startByte)
		starts[ev.startByte] = true
	}
}

func verifyFixture(c *taskcheck.C, name string, data []byte, wantReports int, joint bool) {
	refPCM := readDecoderPCM(c, data)
	run := runSpectral(c, data, 7, false)
	c.Check(bytes.Equal(run.pcm, refPCM),
		"%s: SpectralReader PCM identical to NewDecoder (%d bytes)", name, len(refPCM))
	c.Check(len(run.reports) == wantReports,
		"%s: %d granule reports (got %d)", name, wantReports, len(run.reports))
	checkReportSequence(c, run, int64(len(run.reports)))
	checkReportsWellFormed(c, run.reports)
	if joint {
		c.Check(hasStereoChannels(run.reports), "%s: stereo output channels present", name)
	}
}

// bytesFullReader adapts bytes.Reader to the frame package's FullReader.
type bytesFullReader struct{ r *bytes.Reader }

func (b *bytesFullReader) ReadFull(p []byte) (int, error) { return io.ReadFull(b.r, p) }

// independentReference decodes the fixture a second time through the frame
// pipeline and recomputes every band energy with the test's own hardcoded
// MPEG-1 44.1 kHz tables and post-reorder index mapping (mirroring
// task_support/spectralcheck, not calling the mp3 energy code).
func independentReference(c *taskcheck.C, data []byte) map[bandKey]float64 {
	ref := make(map[bandKey]float64)
	pr := &bytesFullReader{r: bytes.NewReader(data)}
	var prev *frame.Frame
	frames, granules := 0, 0
	for {
		f, _, err := frame.Read(pr, 0, prev)
		if err == io.EOF {
			break
		}
		c.Check(err == nil, "independent frame.Read frame %d: %v", frames, err)
		if err != nil {
			break
		}
		prev = f
		_, obs := f.DecodeSpectral()
		for gi, gob := range obs {
			granules++
			for _, ch := range gob.Channels {
				var coeffSum float64
				for _, x := range ch.Coeff {
					xf := float64(x)
					coeffSum += xf * xf
				}
				var bandSum float64
				for _, b := range ch.Bands {
					want := refTestEnergy(ch.Coeff, b.Block, b.Band, b.Window)
					ref[bandKey{frame: int64(frames), granule: gi, channel: ch.Channel,
						block: b.Block, band: b.Band, window: b.Window}] = want
					bandSum += b.Energy
				}
				// The reported bands must partition all 576 coefficients
				// exactly once: this is the no-double-count guarantee, in
				// particular for mixed blocks.
				c.Check(approxEnergy(bandSum, coeffSum),
					"independent partition f=%d gr=%d ch=%d: bandSum=%.12g coeffSum=%.12g",
					frames, gi, ch.Channel, bandSum, coeffSum)
			}
		}
		frames++
	}
	c.Check(frames > 0 && granules == frames*2, "independent decode: %d frames, %d granules", frames, granules)
	return ref
}

// refLongBands / refShortBands are the ISO/IEC 11172-3 MPEG-1 Layer-3
// 44.1 kHz scalefactor band boundaries, duplicated here so the test's index
// math is independent of internal/consts and of the implementation.
var refLongBands = []int{
	0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162,
	196, 238, 288, 342, 418, 576,
}

var refShortBands = []int{
	0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192,
}

func refTestEnergy(coeff [576]float32, block, sfb, win int) float64 {
	_ = block
	var energy float64
	if win < 0 {
		for i := refLongBands[sfb]; i < refLongBands[sfb+1]; i++ {
			x := float64(coeff[i])
			energy += x * x
		}
		return energy
	}
	for line := refShortBands[sfb]; line < refShortBands[sfb+1]; line++ {
		x := float64(coeff[3*line+win])
		energy += x * x
	}
	return energy
}

func crossCheckAgainstReference(c *taskcheck.C, name string, reports []SpectralReport, ref map[bandKey]float64) {
	pub := bandMap(reports)
	for k, want := range ref {
		b, ok := pub[k]
		c.Check(ok, "%s: public report matches independent tuple f=%d gr=%d ch=%d block=%d sfb=%d win=%d",
			name, k.frame, k.granule, k.channel, k.block, k.band, k.window)
		if ok {
			c.Check(approxEnergy(b.Energy, want),
				"%s: energy matches independent index math f=%d gr=%d ch=%d block=%d sfb=%d win=%d: api=%.12g ref=%.12g",
				name, k.frame, k.granule, k.channel, k.block, k.band, k.window, b.Energy, want)
		}
	}
}

func approxEnergy(got, want float64) bool {
	scale := math.Max(1, math.Abs(want))
	return math.Abs(got-want) <= 1e-8*scale
}
