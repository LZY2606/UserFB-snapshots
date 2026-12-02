// Command spectralcheck is the independent verification program for the
// spectral band-energy observation added to package mp3.
//
// It does not share any energy-indexing code with the implementation: the
// MPEG-1 Layer-3 44.1 kHz scalefactor tables and the post-reorder index
// mapping are written here from the bitstream specification. It then:
//
//   - drives the public mp3.SpectralReader entry with 7-byte reads and
//     collects one report per granule;
//   - drives the low-level frame decoder separately and recomputes every
//     band energy from the observation-point coefficient snapshot with the
//     independent mapping;
//   - checks that the reported bands partition the full 576 coefficients
//     exactly once (no overlapping/double-counted frequency points);
//   - compares the spectral reader's PCM byte-for-byte with mp3.NewDecoder;
//   - cross-checks the minimp3/ISO conformance reference PCM;
//   - selects several real nonzero mixed-block bands and prints GOLDEN lines
//     (with distinct left/right and three-window expectations) that are
//     embedded as known values in spectral_report_test.go.
//
// It uses only the Go standard library plus the repository's own packages.
//
// Usage:
//
//	go run ./task_support/spectralcheck [-mp3 testdata/spectral_joint_mixed.mp3]
//	                                  [-ref testdata/spectral_joint_mixed.reference.pcm]
package main

import (
	"bytes"
	"encoding/binary"
	"flag"
	"fmt"
	"io"
	"math"
	"os"
	"sort"

	"github.com/hajimehoshi/go-mp3"
	"github.com/hajimehoshi/go-mp3/internal/frame"
)

// Independent MPEG-1 Layer-3, 44.1 kHz scalefactor band tables (ISO/IEC
// 11172-3), hardcoded here so the checker's index math does not call the
// implementation's table helpers.
var refLongBands = []int{
	0, 4, 8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90, 110, 134, 162,
	196, 238, 288, 342, 418, 576,
}

var refShortBands = []int{
	0, 4, 8, 12, 16, 22, 30, 40, 52, 66, 84, 106, 136, 192,
}

type fullReader struct{ r *bytes.Reader }

func (f *fullReader) ReadFull(b []byte) (int, error) { return io.ReadFull(f.r, b) }

type failure struct {
	n       int
	checks  int
	verbose bool
}

func (f *failure) check(ok bool, format string, args ...interface{}) {
	f.checks++
	if ok {
		if f.verbose {
			fmt.Printf("  ok   "+format+"\n", args...)
		}
		return
	}
	f.n++
	fmt.Printf("  FAIL "+format+"\n", args...)
}

// refEnergy computes sum(x*x) for one band/window using the independent
// mapping. The long/short choice follows the window marker exactly as the
// spec pipeline does: Window < 0 denotes a long-window band (long scalefactor
// table); Window 0..2 denotes a post-reorder short-window band. This also
// handles mixed blocks, whose low bands are long (Window == -1, sfb 0..7)
// and whose high bands are short (sfb 3..12).
func refEnergy(coeff [576]float32, block, sfb, win int) float64 {
	_ = block
	var e float64
	if win < 0 { // long-window scalefactor band
		lo, hi := refLongBands[sfb], refLongBands[sfb+1]
		for i := lo; i < hi; i++ {
			x := float64(coeff[i])
			e += x * x
		}
		return e
	}
	// Short window w of band sfb, post-reorder layout: index = 3*line+w.
	lo, hi := refShortBands[sfb], refShortBands[sfb+1]
	for line := lo; line < hi; line++ {
		x := float64(coeff[3*line+win])
		e += x * x
	}
	return e
}

func energyClose(got, want float64) bool {
	scale := math.Max(1, math.Abs(want))
	return math.Abs(got-want) <= 1e-9*scale
}

func main() {
	mp3Path := flag.String("mp3", "testdata/spectral_joint_mixed.mp3", "MP3/Layer-3 vector to verify")
	refPath := flag.String("ref", "testdata/spectral_joint_mixed.reference.pcm", "native-channel reference PCM (optional)")
	verbose := flag.Bool("v", false, "print every per-band check")
	dumpFrame := flag.Int("dump", -1, "dump all bands of this frame index and exit")
	scanMixed := flag.Bool("scan-mixed", false, "list mixed frames with varied short-window energies and exit")
	flag.Parse()

	data, err := os.ReadFile(*mp3Path)
	if err != nil {
		fmt.Fprintf(os.Stderr, "read mp3: %v\n", err)
		os.Exit(2)
	}
	fail := &failure{verbose: *verbose}
	fmt.Printf("vector %s (%d bytes)\n", *mp3Path, len(data))

	// ---- Public API pass: SpectralReader with 7-byte reads ----------------
	var reports []mp3.SpectralReport
	sr, err := mp3.NewSpectralReader(bytes.NewReader(data), func(rep mp3.SpectralReport) {
		reports = append(reports, rep)
	})
	if err != nil {
		fmt.Fprintf(os.Stderr, "NewSpectralReader: %v\n", err)
		os.Exit(2)
	}
	var spectralPCM []byte
	chunk := make([]byte, 7)
	reads := 0
	for {
		n, rerr := sr.Read(chunk)
		reads++
		spectralPCM = append(spectralPCM, chunk[:n]...)
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			fmt.Fprintf(os.Stderr, "SpectralReader.Read: %v\n", rerr)
			os.Exit(2)
		}
	}
	fmt.Printf("public reader: rate=%d reads=%d pcm=%d bytes reports=%d\n",
		sr.SampleRate(), reads, len(spectralPCM), len(reports))
	if *dumpFrame >= 0 {
		for _, rep := range reports {
			if int(rep.FrameIndex) != *dumpFrame {
				continue
			}
			fmt.Printf("REPORT frame=%d gr=%d sampleStart=%d bands=%d\n",
				rep.FrameIndex, rep.Granule, rep.SampleStart, len(rep.Bands))
			for _, b := range rep.Bands {
				fmt.Printf("  ch=%d block=%d sfb=%2d win=%d start=%3d count=%2d energy=%.12g\n",
					b.Channel, b.Block, b.Band, b.Window, b.Start, b.Count, b.Energy)
			}
		}
		return
	}
	if *scanMixed {
		type kk struct{ f, g, ch, block, sfb, win int }
		band := map[kk]mp3.SpectralBandLevel{}
		hasCh1 := map[int]bool{}
		for _, rep := range reports {
			for _, b := range rep.Bands {
				band[kk{int(rep.FrameIndex), b.Granule, b.Channel, int(b.Block), b.Band, b.Window}] = b
				if b.Channel == 1 {
					hasCh1[int(rep.FrameIndex)] = true
				}
			}
		}
		for fi := 0; fi < 128; fi++ {
			if !hasCh1[fi] {
				continue // mono frames cannot show L/R
			}
			for gr := 0; gr < 2; gr++ {
				for _, blk := range []int{1, 2} {
					for sfb := 0; sfb <= 11; sfb++ {
						var e [2][3]float64
						any := false
						for ch := 0; ch < 2; ch++ {
							for w := 0; w < 3; w++ {
								if b, ok := band[kk{fi, gr, ch, blk, sfb, w}]; ok {
									e[ch][w] = b.Energy
									if b.Energy != 0 {
										any = true
									}
								}
							}
						}
						if !any {
							continue
						}
						wVar := (e[0][0] != e[0][1] || e[0][1] != e[0][2]) ||
							(e[1][0] != e[1][1] || e[1][1] != e[1][2])
						lrDiff := e[0][0] != e[1][0] || e[0][1] != e[1][1] || e[0][2] != e[1][2]
						if wVar || lrDiff {
							fmt.Printf("CAND blk=%d f=%d gr=%d sfb=%2d | L w0..2=%.6g %.6g %.6g | R w0..2=%.6g %.6g %.6g | winVar=%v lrDiff=%v\n",
								blk, fi, gr, sfb, e[0][0], e[0][1], e[0][2], e[1][0], e[1][1], e[1][2], wVar, lrDiff)
						}
					}
				}
			}
		}
		return
	}
	fail.check(sr.SampleRate() == 44100, "sample rate is 44100 (got %d)", sr.SampleRate())
	fail.check(reads > len(spectralPCM)/7, "used many small (7-byte) reads (reads=%d)", reads)

	// ---- Original Decoder PCM identity ------------------------------------
	dec, err := mp3.NewDecoder(bytes.NewReader(data))
	if err != nil {
		fmt.Fprintf(os.Stderr, "NewDecoder: %v\n", err)
		os.Exit(2)
	}
	decPCM, err := io.ReadAll(dec)
	if err != nil {
		fmt.Fprintf(os.Stderr, "read decoder: %v\n", err)
		os.Exit(2)
	}
	fail.check(bytes.Equal(spectralPCM, decPCM),
		"SpectralReader PCM byte-identical to NewDecoder (%d bytes)", len(decPCM))
	fail.check(len(spectralPCM)%(2*576*4) == 0 && len(spectralPCM) > 0,
		"PCM length is a whole number of MPEG-1 granule pairs (got %d bytes)", len(spectralPCM))

	// ---- Independent frame-level reference -------------------------------
	fr := &fullReader{r: bytes.NewReader(data)}
	// skip any tag (the conformance vector starts with a frame sync)
	head := make([]byte, 3)
	if _, err := io.ReadFull(fr.r, head); err != nil {
		fmt.Fprintf(os.Stderr, "head: %v\n", err)
		os.Exit(2)
	}
	switch string(head) {
	case "TAG":
		io.ReadFull(fr.r, make([]byte, 125))
	case "ID3":
		buf := make([]byte, 3)
		io.ReadFull(fr.r, buf)
		buf = make([]byte, 4)
		io.ReadFull(fr.r, buf)
		size := uint32(buf[0])<<21 | uint32(buf[1])<<14 | uint32(buf[2])<<7 | uint32(buf[3])
		io.ReadFull(fr.r, make([]byte, size))
	default:
		fr.r.Seek(0, io.SeekStart)
	}

	type frameRef struct {
		nch int
		pcm []byte
		obs []frame.SpectralGranuleObs
	}
	var frameRefs []frameRef
	var prev *frame.Frame
	frameCount := 0
	for {
		f, _, rerr := frame.Read(fr, 0, prev)
		if rerr == io.EOF {
			break
		}
		if rerr != nil {
			fmt.Printf("frame parse stopped at %d: %v\n", frameCount, rerr)
			break
		}
		prev = f
		pcm, obs := f.DecodeSpectral()
		nch := len(obs[0].Channels)
		frameRefs = append(frameRefs, frameRef{nch: nch, pcm: pcm, obs: obs})
		frameCount++
	}
	fail.check(frameCount > 0, "independent frame parse decoded %d frames", frameCount)

	// Index public reports by tuple.
	type key struct{ fr, gr, ch, block, band, win int }
	pub := map[key]mp3.SpectralBandLevel{}
	uniq := map[key]int{}
	for ord, rep := range reports {
		wantStart := int64(ord) * 576
		fail.check(rep.SampleStart == wantStart,
			"report ordinal=%d frame=%d gr=%d SampleStart=%d want=%d",
			ord, rep.FrameIndex, rep.Granule, rep.SampleStart, wantStart)
		fail.check(rep.ByteStart == rep.SampleStart*4, "ByteStart == SampleStart*4 for frame=%d gr=%d", rep.FrameIndex, rep.Granule)
		for _, b := range rep.Bands {
			k := key{int(rep.FrameIndex), b.Granule, b.Channel, int(b.Block), b.Band, b.Window}
			if _, dup := pub[k]; dup {
				fail.check(false, "duplicate report band tuple %+v", k)
			}
			pub[k] = b
			uniq[k]++
		}
	}
	fail.check(len(reports) == frameCount*2, "one report per granule: %d reports for %d frames", len(reports), frameCount)

	mixedFrames := 0
	stereoMixedFrames := 0

	for fi, fr0 := range frameRefs {
		for gi, gob := range fr0.obs {
			for _, chobs := range gob.Channels {
				// Independent recomputation + partition completeness.
				var reportedSum float64
				var coeffSum float64
				for _, x := range chobs.Coeff {
					xf := float64(x)
					coeffSum += xf * xf
				}
				for _, b := range chobs.Bands {
					want := refEnergy(chobs.Coeff, b.Block, b.Band, b.Window)
					fail.check(energyClose(b.Energy, want),
						"frame energy f=%d gr=%d ch=%d block=%d sfb=%d win=%d: impl=%.12g ref=%.12g",
						fi, gi, chobs.Channel, b.Block, b.Band, b.Window, b.Energy, want)
					reportedSum += b.Energy

					// Public projection must carry the same value and descriptor.
					outCh := chobs.Channel
					pb, ok := pub[key{fi, gi, outCh, b.Block, b.Band, b.Window}]
					fail.check(ok, "public report has tuple f=%d gr=%d ch=%d block=%d sfb=%d win=%d",
						fi, gi, outCh, b.Block, b.Band, b.Window)
					if ok {
						fail.check(pb.Energy == b.Energy && pb.Start == b.Start && pb.Count == b.Count,
							"public projection matches frame band f=%d gr=%d ch=%d sfb=%d win=%d",
							fi, gi, outCh, b.Band, b.Window)
					}
					if fr0.nch == 1 {
						// Mono duplication: channel 1 must mirror channel 0.
						pb1, ok1 := pub[key{fi, gi, 1, b.Block, b.Band, b.Window}]
						fail.check(ok1 && pb1.Energy == b.Energy,
							"mono duplicated channel 1 matches ch0 f=%d gr=%d sfb=%d win=%d",
							fi, gi, b.Band, b.Window)
					}
				}
				fail.check(energyClose(reportedSum, coeffSum) && math.Abs(reportedSum-coeffSum) <= 1e-10*math.Max(1, coeffSum),
					"bands partition all 576 coefficients once f=%d gr=%d ch=%d: bandsSum=%.12g coeffSum=%.12g",
					fi, gi, chobs.Channel, reportedSum, coeffSum)
			}
		}
		// Count frames that are joint-stereo mode with mixed blocks, via the
		// public reports (Channel 0/1 both present and BlockMixed bands).
		hasMixed := false
		for _, gob := range fr0.obs {
			for _, chobs := range gob.Channels {
				for _, b := range chobs.Bands {
					if b.Block == frame.SpectralBlockMixed {
						hasMixed = true
					}
				}
			}
		}
		if hasMixed {
			mixedFrames++
			if fr0.nch == 2 {
				stereoMixedFrames++
			}
		}
	}
	fmt.Printf("mixed-block frames: %d (stereo-source frames among them: %d)\n", mixedFrames, stereoMixedFrames)
	fail.check(mixedFrames > 0, "vector contains mixed-block frames (got %d)", mixedFrames)

	// ---- Emit golden known-value candidates ------------------------------
	// The hard golden assertions live in spectral_report_test.go. This
	// independent program additionally picks the most strongly separated
	// three-window group and the strongest left/right pair and prints their
	// values so the embedded constants can be traced to an independent
	// index/energy recomputation.
	fmt.Println("\nGOLDEN candidates:")
	type wg struct{ fr, gr, ch, block, band int }
	winGroups := map[wg][3]float64{}
	for k, b := range pub {
		if k.win >= 0 && k.win < 3 && (k.block == 1 || k.block == 2) {
			gk := wg{k.fr, k.gr, k.ch, k.block, k.band}
			e := winGroups[gk]
			e[k.win] = b.Energy
			winGroups[gk] = e
		}
	}
	type wCand struct {
		g      wg
		e      [3]float64
		spread float64
	}
	var wCands []wCand
	for g, e := range winGroups {
		mn := math.Min(math.Min(e[0], e[1]), e[2])
		mx := math.Max(math.Max(e[0], e[1]), e[2])
		if mn <= 0 || e[0] == e[1] && e[1] == e[2] {
			continue
		}
		wCands = append(wCands, wCand{g, e, (mx - mn) / mx})
	}
	sort.Slice(wCands, func(i, j int) bool { return wCands[i].spread > wCands[j].spread })
	if len(wCands) > 0 {
		c := wCands[0]
		fmt.Printf("WINDOW-GROUP spread=%.3f frame=%d gr=%d ch=%d block=%d sfb=%d (energies %.6g %.6g %.6g)\n",
			c.spread, c.g.fr, c.g.gr, c.g.ch, c.g.block, c.g.band, c.e[0], c.e[1], c.e[2])
		for w := 0; w < 3; w++ {
			fmt.Printf("GOLDEN {frame:%d, granule:%d, channel:%d, block:%d, band:%d, window:%d, energy:%.12g}\n",
				c.g.fr, c.g.gr, c.g.ch, c.g.block, c.g.band, w, c.e[w])
		}
	} else {
		fmt.Println("WINDOW-GROUP: no three-window group with distinct nonzero energies in this vector")
	}

	type lrKey struct{ fr, gr, block, band, win int }
	type lrCand struct {
		k         lrKey
		l, r, rel float64
	}
	var lrCands []lrCand
	for k, bl := range pub {
		if k.ch != 0 {
			continue
		}
		br, ok := pub[key{k.fr, k.gr, 1, k.block, k.band, k.win}]
		if !ok || bl.Energy == br.Energy {
			continue
		}
		mx := math.Max(bl.Energy, br.Energy)
		rel := 0.0
		if mx > 0 {
			rel = math.Abs(bl.Energy-br.Energy) / mx
		}
		lrCands = append(lrCands, lrCand{lrKey{k.fr, k.gr, k.block, k.band, k.win}, bl.Energy, br.Energy, rel})
	}
	sort.Slice(lrCands, func(i, j int) bool { return lrCands[i].rel > lrCands[j].rel })
	for i := 0; i < len(lrCands) && i < 6; i++ {
		c := lrCands[i]
		fmt.Printf("LR-GOLDEN {frame:%d, granule:%d, block:%d, band:%d, window:%d, left:%.12g, right:%.12g, relDiff:%.3f}\n",
			c.k.fr, c.k.gr, c.k.block, c.k.band, c.k.win, c.l, c.r, c.rel)
	}
	if len(lrCands) == 0 {
		fmt.Println("LR-GOLDEN: no left/right differing band (mono vector or duplicated channels)")
	}

	// ---- Optional reference PCM cross-check (native-channel layout) ------
	if refBytes, err := os.ReadFile(*refPath); err == nil {
		refSamples := make([]int16, len(refBytes)/2)
		for i := range refSamples {
			refSamples[i] = int16(binary.LittleEndian.Uint16(refBytes[2*i:]))
		}
		refIdx := 0
		maxDiff := int64(0)
		sumAbs := int64(0)
		nCmp := 0
		for _, fr0 := range frameRefs {
			nch := fr0.nch
			// go-mp3 frame PCM: 1152 stereo sample frames, 4 bytes each.
			pcm := fr0.pcm
			for k := 0; k < 1152; k++ {
				mpL := int16(binary.LittleEndian.Uint16(pcm[4*k:]))
				if nch == 1 {
					if refIdx >= len(refSamples) {
						break
					}
					rs := refSamples[refIdx]
					refIdx++
					d := absDiff(int64(mpL), int64(rs))
					if d > maxDiff {
						maxDiff = d
					}
					sumAbs += d
					nCmp++
				} else {
					mpR := int16(binary.LittleEndian.Uint16(pcm[4*k+2:]))
					if refIdx+1 >= len(refSamples) {
						break
					}
					rL := refSamples[refIdx]
					rR := refSamples[refIdx+1]
					refIdx += 2
					for _, pair := range [][2]int64{{int64(mpL), int64(rL)}, {int64(mpR), int64(rR)}} {
						d := absDiff(pair[0], pair[1])
						if d > maxDiff {
							maxDiff = d
						}
						sumAbs += d
						nCmp++
					}
				}
			}
		}
		fmt.Printf("reference PCM cross-check: compared=%d samples maxAbsDiff=%d meanAbsDiff=%.2f (ref samples=%d consumed=%d)\n",
			nCmp, maxDiff, float64(sumAbs)/math.Max(1, float64(nCmp)), len(refSamples), refIdx)
		fail.check(maxDiff < 4000, "go-mp3 PCM stays close to minimp3/ISO reference PCM (maxAbsDiff=%d)", maxDiff)
	} else {
		fmt.Printf("reference PCM not available (%v); skipping PCM cross-check\n", err)
	}

	if fail.n > 0 {
		fmt.Printf("\nSPECTRALCHECK FAILED: %d/%d checks failed\n", fail.n, fail.checks)
		os.Exit(1)
	}
	fmt.Printf("\nSPECTRALCHECK OK (%d assertions)\n", fail.checks)
}

func absDiff(a, b int64) int64 {
	if a > b {
		return a - b
	}
	return b - a
}
