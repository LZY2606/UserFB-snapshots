package meltysynth_test

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"sync/atomic"
	"testing"

	m "github.com/sinshu/go-meltysynth/meltysynth"
	"github.com/sinshu/go-meltysynth/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Fixture construction
// ---------------------------------------------------------------------------

func le16(b []byte, x uint16) []byte { return binary.LittleEndian.AppendUint16(b, x) }
func le32(b []byte, x uint32) []byte { return binary.LittleEndian.AppendUint32(b, x) }
func s16(b []byte, x int16) []byte   { return le16(b, uint16(x)) }

func fixedName(s string) []byte {
	b := make([]byte, 20)
	copy(b, s)
	return b
}

func riffChunk(id string, payload []byte) []byte {
	b := append([]byte(id), 0, 0, 0, 0)
	binary.LittleEndian.PutUint32(b[4:], uint32(len(payload)))
	b = append(b, payload...)
	if len(payload)%2 != 0 {
		b = append(b, 0)
	}
	return b
}

func riffList(form string, children ...[]byte) []byte {
	payload := append([]byte(form), bytes.Join(children, nil)...)
	return riffChunk("LIST", payload)
}

// sampledef is one shdr row.
type sampledef struct {
	name      string
	start     uint32
	end       uint32
	startLoop uint32
	endLoop   uint32
	rate      uint32
	sampleTyp uint16
}

// instrumentdef is one instrument zone with a sample id and a sample mode.
type instrumentdef struct {
	sampleID   uint16
	sampleMode uint16
}

// fontspec builds an sf2 in INFO/sdta/pdta order. Lists can be replaced
// independently so failures can be injected.
type fontspec struct {
	samples     []int16
	sampleDefs  []sampledef
	instruments []instrumentdef
	sm24        []byte
	extraSdta   []byte
	mutateInfo  func([]byte) []byte
	mutatePdta  func([]byte) []byte
	mutateRiff  func([]byte) []byte
}

// buildFont constructs a valid, single-preset SF2.
func buildFont(spec fontspec) []byte {
	count := len(spec.samples)

	var smpl []byte
	for _, x := range spec.samples {
		smpl = s16(smpl, x)
	}
	sdta := riffChunk("smpl", smpl)
	if spec.sm24 != nil {
		sdta = append(sdta, riffChunk("sm24", spec.sm24)...)
	}
	sdta = append(sdta, spec.extraSdta...)

	// phdr: one preset with one zone, followed by the terminator.
	phdr := fixedName("P")
	phdr = le16(phdr, 0) // patch
	phdr = le16(phdr, 0) // bank
	phdr = le16(phdr, 0) // zone start
	phdr = le32(phdr, 0)
	phdr = le32(phdr, 0)
	phdr = le32(phdr, 0)
	phdr = append(phdr, fixedName("EOP")...)
	phdr = le16(phdr, 0) // patch
	phdr = le16(phdr, 0) // bank
	phdr = le16(phdr, 2) // terminator zone start
	phdr = le32(phdr, 0) // library
	phdr = le32(phdr, 0) // genre
	phdr = le32(phdr, 0) // morphology

	// pbag: global zone (0 generators), the real zone (1 generator),
	// terminator.
	pbag := le16(le16(nil, 0), 0)
	pbag = le16(le16(pbag, 0), 0)
	pbag = le16(le16(pbag, 1), 0)

	pgen := le16(le16(nil, 41), 0) // gen_Instrument -> instrument 0
	pgen = le16(le16(pgen, 0), 0)  // terminator

	inst := fixedName("I")
	inst = le16(inst, 0) // zone start
	inst = append(inst, fixedName("EOI")...)
	inst = le16(inst, uint16(2*len(spec.instruments))) // terminator zone start

	var igen []byte
	for _, def := range spec.instruments {
		igen = le16(igen, 53) // gen_SampleID
		igen = le16(igen, def.sampleID)
		igen = le16(igen, 54) // gen_SampleModes
		igen = le16(igen, def.sampleMode)
	}
	igen = le16(le16(igen, 0), 0)

	// ibag: for each instrument an empty global zone and its real zone, then
	// the terminator.
	ibag := le16(le16(nil, 0), 0)
	genIndex := uint16(0)
	for range spec.instruments {
		ibag = le16(le16(ibag, genIndex), 0) // global zone
		genIndex += 2
		ibag = le16(le16(ibag, genIndex), 0) // real zone
	}
	ibag = le16(le16(ibag, genIndex), 0)

	shdr := []byte{}
	for _, def := range spec.sampleDefs {
		shdr = append(shdr, fixedName(def.name)...)
		shdr = le32(shdr, def.start)
		shdr = le32(shdr, def.end)
		shdr = le32(shdr, def.startLoop)
		shdr = le32(shdr, def.endLoop)
		shdr = le32(shdr, def.rate)
		shdr = append(shdr, 60)
		shdr = append(shdr, 0)
		shdr = le16(shdr, 0)
		shdr = le16(shdr, def.sampleTyp)
	}
	shdr = append(shdr, fixedName("EOS")...)
	shdr = le32(shdr, uint32(count)) // start
	shdr = le32(shdr, uint32(count)) // end
	shdr = le32(shdr, 0)             // start loop
	shdr = le32(shdr, 0)             // end loop
	shdr = le32(shdr, 22050)         // sample rate
	shdr = append(shdr, 0, 0, 0, 0, 0, 0)

	pdta := riffList("pdta",
		riffChunk("phdr", phdr),
		riffChunk("pbag", pbag),
		riffChunk("pmod", nil),
		riffChunk("pgen", pgen),
		riffChunk("inst", inst),
		riffChunk("ibag", ibag),
		riffChunk("imod", nil),
		riffChunk("igen", igen),
		riffChunk("shdr", shdr),
	)
	if spec.mutatePdta != nil {
		pdta = spec.mutatePdta(pdta)
	}

	info := []byte{}
	info = append(info, riffChunk("ifil", append(le16(nil, 2), le16(nil, 1)...))...)
	info = append(info, riffChunk("isng", []byte("EMU8000\x00"))...)
	info = append(info, riffChunk("INAM", []byte("PagedTest\x00"))...)
	if spec.mutateInfo != nil {
		info = spec.mutateInfo(info)
	}

	body := append([]byte("sfbk"), riffList("INFO", info)...)
	body = append(body, riffList("sdta", sdta)...)
	body = append(body, pdta...) // pdta is already a LIST chunk
	data := riffChunk("RIFF", body)
	if spec.mutateRiff != nil {
		data = spec.mutateRiff(data)
	}
	return data
}

// locateSmpl returns the payload offset and byte size of the smpl chunk.
func locateSmpl(t *testing.T, data []byte) (int64, int64) {
	t.Helper()
	at := bytes.Index(data, []byte("smpl"))
	if at < 0 || at+8 > len(data) {
		t.Fatal("fixture has no smpl chunk")
	}
	size := int64(binary.LittleEndian.Uint32(data[at+4:]))
	return int64(at + 8), size
}

// spanReader records every ReadAt call and injects a one-shot short read or a
// persistent custom error for a chosen absolute byte.
type spanReader struct {
	data    []byte
	failAt  int64
	failErr error
	shortAt int64
	reads   int64
	spans   []readSpan
}

type readSpan struct {
	off  int64
	size int64
}

func newSpanReader(data []byte) *spanReader {
	return &spanReader{data: data, failAt: -1, shortAt: -1}
}

func (r *spanReader) ReadAt(p []byte, off int64) (int, error) {
	atomic.AddInt64(&r.reads, 1)
	r.spans = append(r.spans, readSpan{off: off, size: int64(len(p))})
	if r.failErr != nil && r.failAt >= 0 && off <= r.failAt && r.failAt < off+int64(len(p)) {
		return 0, r.failErr
	}
	if r.shortAt >= 0 && off <= r.shortAt && r.shortAt < off+int64(len(p)) {
		r.shortAt = -1
		if off >= int64(len(r.data)) {
			return 0, io.EOF
		}
		n := int(int64(len(r.data)) - off)
		if n >= len(p) {
			n = len(p) - 1
		}
		copy(p[:n], r.data[off:off+int64(n)])
		return n, nil
	}
	if off >= int64(len(r.data)) {
		return 0, io.EOF
	}
	n := copy(p, r.data[off:])
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

// ---------------------------------------------------------------------------
// Virtual font: a synthetically huge smpl behind ReadAt
// ---------------------------------------------------------------------------

type virtualFontHeader struct {
	size        int64
	smplOff     int64
	smplBytes   int64
	leadSamples int32
	shape       []byte // the real font, with smpl size patched and the pool removed
	trailOff    int64
	trail       []byte // the pdta/info chunks that follow smpl
	lead        []int16
}

func (v *virtualFontHeader) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 {
		return 0, errors.New("negative offset")
	}
	if off >= v.size {
		return 0, io.EOF
	}
	end := off + int64(len(p))
	if end > v.size {
		end = v.size
	}
	for i := int64(0); i < end-off; i++ {
		absolute := off + i
		switch {
		case absolute < v.smplOff:
			p[i] = v.shape[absolute]
		case absolute < v.smplOff+v.trailOff:
			sample := int32((absolute - v.smplOff) / 2)
			var value int16
			if sample < v.leadSamples {
				value = v.lead[sample]
			} else {
				value = int16((sample*37 + 11) % 2000)
			}
			if (absolute-v.smplOff)%2 == 0 {
				p[i] = byte(uint16(value))
			} else {
				p[i] = byte(uint16(value) >> 8)
			}
		default:
			p[i] = v.trail[absolute-(v.smplOff+v.trailOff)]
		}
	}
	if end-off < int64(len(p)) {
		return int(end - off), io.EOF
	}
	return len(p), nil
}

// buildVirtualFont builds a valid sf2 whose smpl pool is totalSamples long.
// Only the first leadSamples are real; the rest are generated, so a loader
// that reads the pool eagerly would have to touch an enormous amount of data.
func buildVirtualFont(samples []int16, totalSamples int64) *virtualFontHeader {
	font := buildFont(fontspec{
		samples:     samples,
		sampleDefs:  virtualDefs(len(samples)),
		instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
	})
	at := bytes.Index(font, []byte("smpl"))
	if at < 0 {
		panic("virtual fixture has no smpl")
	}
	realBytes := int64(len(samples) * 2)
	virtualBytes := totalSamples * 2
	delta := virtualBytes - realBytes
	c := int64(at + 8)

	// Rebuild the bytes before smpl with the larger RIFF, sdta LIST and smpl
	// sizes, so chunk-size arithmetic stays valid for the virtual layout.
	shape := make([]byte, 0, c)
	shape = append(shape, font[:c]...)
	binary.LittleEndian.PutUint32(shape[4:], uint32(int64(binary.LittleEndian.Uint32(shape[4:]))+delta))
	binary.LittleEndian.PutUint32(shape[at+4:], uint32(virtualBytes))
	// The sdta LIST header is 8 bytes before the first child; the smpl chunk
	// starts at "smpl".
	sdtaListOff := at - 12
	if sdtaListOff < 0 || string(shape[sdtaListOff:sdtaListOff+4]) != "LIST" {
		panic("virtual fixture cannot find the sdta list")
	}
	binary.LittleEndian.PutUint32(shape[sdtaListOff+4:], uint32(int64(binary.LittleEndian.Uint32(shape[sdtaListOff+4:]))+delta))

	trailer := append([]byte{}, font[at+8+len(samples)*2:]...)

	return &virtualFontHeader{
		size:        c + virtualBytes + int64(len(trailer)),
		smplOff:     c,
		smplBytes:   virtualBytes,
		leadSamples: int32(len(samples)),
		shape:       shape,
		trailOff:    virtualBytes,
		trail:       trailer,
		lead:        samples,
	}
}

func virtualDefs(count int) []sampledef {
	return []sampledef{{
		name:      "Lead",
		start:     0,
		end:       uint32(count),
		startLoop: 8,
		endLoop:   56,
		rate:      22050,
	}}
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// synthesisSamples returns deterministic, non-trivial 16-bit audio.
func synthesisSamples(n int) []int16 {
	out := make([]int16, n)
	for i := range out {
		x := int32(i)
		v := (x*419 + 1237) % 3000
		if (x/7)%2 == 1 {
			v = 6000 - v
		}
		if x%11 == 0 {
			v = -v
		}
		out[i] = int16(v)
	}
	return out
}

func testSettings(blockSize int32) *m.SynthesizerSettings {
	s := m.NewSynthesizerSettings(22050)
	s.BlockSize = blockSize
	s.EnableReverbAndChorus = false
	return s
}

func mustPaged(t *testing.T, src *spanReader, pageFrames, maxPages int) *m.SoundFont {
	t.Helper()
	sf, err := m.NewSoundFontReaderAt(src, int64(len(src.data)), pageFrames, maxPages)
	if err != nil {
		t.Fatalf("NewSoundFontReaderAt: %v", err)
	}
	return sf
}

func mustEager(t *testing.T, data []byte) *m.SoundFont {
	t.Helper()
	sf, err := m.NewSoundFont(bytes.NewReader(data))
	if err != nil {
		t.Fatalf("NewSoundFont: %v", err)
	}
	return sf
}

func renderEager(t *testing.T, sf *m.SoundFont, notes []int32, frames int, settings *m.SynthesizerSettings) ([]float32, []float32) {
	t.Helper()
	synth, err := m.NewSynthesizer(sf, settings)
	if err != nil {
		t.Fatal(err)
	}
	for _, key := range notes {
		synth.NoteOn(0, key, 100)
	}
	left, right := make([]float32, frames), make([]float32, frames)
	synth.Render(left, right)
	return left, right
}

func comparePCM(c *taskcheck.C, label string, gotL, gotR, wantL, wantR []float32) {
	c.Check(len(gotL) == len(wantL) && len(gotR) == len(wantR), "%s: buffer lengths differ", label)
	n := len(gotL)
	if len(wantL) < n {
		n = len(wantL)
	}
	if len(gotR) < n {
		n = len(gotR)
	}
	if len(wantR) < n {
		n = len(wantR)
	}
	mismatch := -1
	for i := 0; i < n; i++ {
		if gotL[i] != wantL[i] || gotR[i] != wantR[i] {
			mismatch = i
			break
		}
	}
	c.Check(mismatch < 0, "%s: PCM differs at frame %d", label, mismatch)
}

func energyOf(c *taskcheck.C, label string, left, right []float32) float64 {
	energy := 0.0
	for i := range left {
		energy += float64(left[i]*left[i] + right[i]*right[i])
	}
	c.Check(energy > 1e-3, "%s: expected audible output, energy=%v", label, energy)
	return energy
}

// ---------------------------------------------------------------------------
// TestPagedFontLoad
// ---------------------------------------------------------------------------

func TestPagedFontLoad(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		samples := synthesisSamples(71)
		data := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  virtualDefs(70),
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
		})
		smplOff, smplBytes := locateSmpl(t, data)
		c.Check(smplBytes == int64(len(samples)*2), "fixture smpl size = %d, want %d", smplBytes, len(samples)*2)

		src := newSpanReader(data)
		sf, err := m.NewSoundFontReaderAt(src, int64(len(data)), 4, 2)
		c.Check(err == nil, "load: %v", err)
		if err != nil {
			return
		}

		// Loading must not read one byte of the smpl payload.
		payloadRead := int64(0)
		for _, span := range src.spans {
			lo, hi := span.off, span.off+span.size
			if lo < smplOff {
				lo = smplOff
			}
			if hi > smplOff+smplBytes {
				hi = smplOff + smplBytes
			}
			if hi > lo {
				payloadRead += hi - lo
			}
		}
		c.Check(payloadRead == 0, "load read %d bytes of the smpl payload", payloadRead)
		c.Check(len(src.spans) > 0 && src.spans[0].off == 0, "the loader must read the RIFF header")

		c.Check(sf.WaveData == nil, "WaveData must stay nil, got %d samples", len(sf.WaveData))
		c.Check(sf.BitsPerSample == 16, "BitsPerSample = %d", sf.BitsPerSample)
		c.Check(len(sf.Presets) == 1 && len(sf.Instruments) == 1, "unexpected metadata: presets=%d instruments=%d", len(sf.Presets), len(sf.Instruments))
		c.Check(sf.Info.BankName == "PagedTest", "INFO not parsed: %q", sf.Info.BankName)
		c.Check(sf.Info.Version.Major == 2 && sf.Info.Version.Minor == 1, "INFO version %v", sf.Info.Version)
		c.Check(len(sf.SampleHeaders) == 1, "sample headers: %d", len(sf.SampleHeaders))

		resident, capacity, loads := sf.SampleCacheStats()
		c.Check(resident == 0 && capacity == 2 && loads == 0, "fresh stats = %d/%d/%d", resident, capacity, loads)

		if len(sf.Presets) == 1 && len(sf.Presets[0].Regions) == 1 {
			instrument := sf.Presets[0].Regions[0].Instrument
			c.Check(instrument != nil && len(instrument.Regions) == 1, "instrument regions: %v", instrument)
			if instrument != nil && len(instrument.Regions) == 1 {
				region := instrument.Regions[0]
				c.Check(region.Sample.Start == 0 && region.Sample.End == 70, "sample header range [%d,%d)", region.Sample.Start, region.Sample.End)
				c.Check(region.GetSampleModes() == 1, "sample mode = %d", region.GetSampleModes())
			}
		}

		// The eager loader keeps the whole pool and reports zero cache stats.
		eager := mustEager(t, data)
		c.Check(len(eager.WaveData) == len(samples), "eager WaveData length = %d", len(eager.WaveData))
		er, ec, el := eager.SampleCacheStats()
		c.Check(er == 0 && ec == 0 && el == 0, "eager stats = %d/%d/%d", er, ec, el)
		if len(eager.WaveData) == len(samples) {
			same := true
			for i := range samples {
				if eager.WaveData[i] != samples[i] {
					same = false
					break
				}
			}
			c.Check(same, "eager WaveData does not match the fixture")
		}

		// Invalid parameters are rejected before any I/O.
		invalidCases := []struct {
			name       string
			pageFrames int
			maxPages   int
			size       int64
			reader     io.ReaderAt
		}{
			{"pageFrames 0", 0, 1, int64(len(data)), src},
			{"pageFrames 1", 1, 1, int64(len(data)), src},
			{"pageFrames -3", -3, 1, int64(len(data)), src},
			{"maxPages 0", 2, 0, int64(len(data)), src},
			{"maxPages -5", 2, -5, int64(len(data)), src},
			{"nil reader", 2, 1, int64(len(data)), nil},
			{"zero size", 2, 1, 0, src},
			{"negative size", 2, 1, -1, src},
			{"size smaller than RIFF", 2, 1, int64(len(data)) - 100, bytes.NewReader(data)},
		}
		for _, tc := range invalidCases {
			before := atomic.LoadInt64(&src.reads)
			_, err := m.NewSoundFontReaderAt(tc.reader, tc.size, tc.pageFrames, tc.maxPages)
			c.Check(err != nil, "%s: expected an error", tc.name)
			c.Check(atomic.LoadInt64(&src.reads) == before, "%s: rejected load performed I/O", tc.name)
		}

		// 24-bit sample data is rejected.
		data24 := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  virtualDefs(70),
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
			sm24:        make([]byte, 70),
		})
		_, err = m.NewSoundFontReaderAt(bytes.NewReader(data24), int64(len(data24)), 4, 2)
		c.Check(err != nil, "sm24 font must be rejected")

		// A RIFF size larger than the file must be rejected at load time.
		broken := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  virtualDefs(70),
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
			mutateRiff: func(b []byte) []byte {
				out := append([]byte{}, b...)
				binary.LittleEndian.PutUint32(out[4:], uint32(len(out)))
				return out
			},
		})
		_, err = m.NewSoundFontReaderAt(bytes.NewReader(broken), int64(len(broken)), 4, 2)
		c.Check(err != nil, "a RIFF size past the end of the file must be rejected")

		// Metadata that addresses past the pool must be rejected at load time:
		// here the sample header claims 12 samples in a 10-sample pool.
		outOfRange := buildFont(fontspec{
			samples:     synthesisSamples(10),
			sampleDefs:  []sampledef{{name: "Bad", start: 0, end: 12, startLoop: 2, endLoop: 8, rate: 22050}},
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
		})
		_, err = m.NewSoundFontReaderAt(bytes.NewReader(outOfRange), int64(len(outOfRange)), 4, 2)
		c.Check(err != nil, "a sample header past the pool must be rejected")

		// A truncated pdta list must fail cleanly at load time.
		truncated := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  virtualDefs(70),
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
		})
		truncated = truncated[:len(truncated)-20]
		_, err = m.NewSoundFontReaderAt(bytes.NewReader(truncated), int64(len(truncated)), 4, 2)
		c.Check(err != nil, "a truncated file must be rejected")
	})
}

// ---------------------------------------------------------------------------
// TestPagedFontRender
// ---------------------------------------------------------------------------

func TestPagedFontRender(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// 140 samples over pages of 4: many page crossings; fractional loop
		// [19, 97); a long non-looping tail after note-off.
		samples := synthesisSamples(141)
		defs := []sampledef{{
			name:      "Lead",
			start:     0,
			end:       uint32(len(samples) - 1),
			startLoop: 19,
			endLoop:   97,
			rate:      22050,
		}}
		data := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  defs,
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
		})
		eager := mustEager(t, data)

		// ---- Basic equivalence across block sizes, fractional pitch (keys
		// other than 60), multiple voices.
		notes := []int32{60, 64, 67}
		for _, blockSize := range []int32{8, 11, 64, 100} {
			settings := testSettings(blockSize)
			wantL, wantR := renderEager(t, eager, notes, 1500, settings)
			energyOf(c, fmt.Sprintf("eager block=%d", blockSize), wantL, wantR)

			src := newSpanReader(data)
			sf := mustPaged(t, src, 4, 2)
			synth, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "synth: %v", err)
			if err != nil {
				continue
			}
			for _, key := range notes {
				synth.NoteOn(0, key, 100)
			}
			gotL, gotR := make([]float32, 1500), make([]float32, 1500)
			n, err := synth.RenderChecked(gotL, gotR)
			c.Check(err == nil && n == 1500, "block=%d RenderChecked n=%d err=%v", blockSize, n, err)
			comparePCM(c, fmt.Sprintf("multi-voice fractional block=%d", blockSize), gotL, gotR, wantL, wantR)
		}

		// ---- Irregular short renders; two synthesizers share one SoundFont
		// with a one-page cache and evict each other constantly.
		{
			settings := testSettings(16)
			src := newSpanReader(data)
			sf := mustPaged(t, src, 3, 1)

			synthA, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "synth A: %v", err)
			synthB, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "synth B: %v", err)
			if err == nil {
				synthA.NoteOn(0, 60, 100)
				synthB.NoteOn(0, 64, 100)

				eagerA, _ := m.NewSynthesizer(eager, settings)
				eagerB, _ := m.NewSynthesizer(eager, settings)
				eagerA.NoteOn(0, 60, 100)
				eagerB.NoteOn(0, 64, 100)

				chunks := []int{7, 61, 3, 128, 185, 2, 300, 1, 47, 90}
				total := 0
				for _, n := range chunks {
					total += n
				}
				gotAL, gotAR := make([]float32, total), make([]float32, total)
				gotBL, gotBR := make([]float32, total), make([]float32, total)
				wantAL, wantAR := make([]float32, total), make([]float32, total)
				wantBL, wantBR := make([]float32, total), make([]float32, total)

				at := 0
				for _, n := range chunks {
					oa, errA := synthA.RenderChecked(gotAL[at:at+n], gotAR[at:at+n])
					ob, errB := synthB.RenderChecked(gotBL[at:at+n], gotBR[at:at+n])
					c.Check(errA == nil && oa == n, "A chunk n=%d: got %d err %v", n, oa, errA)
					c.Check(errB == nil && ob == n, "B chunk n=%d: got %d err %v", n, ob, errB)
					eagerA.Render(wantAL[at:at+n], wantAR[at:at+n])
					eagerB.Render(wantBL[at:at+n], wantBR[at:at+n])
					at += n
				}
				comparePCM(c, "interleaved A", gotAL, gotAR, wantAL, wantAR)
				comparePCM(c, "interleaved B", gotBL, gotBR, wantBL, wantBR)
				energyOf(c, "interleaved A", wantAL, wantAR)
				energyOf(c, "interleaved B", wantBL, wantBR)

				// Note-off switches both oscillators to the non-looping tail;
				// that tail must stay exact across page boundaries too.
				synthA.NoteOff(0, 60)
				eagerA.NoteOff(0, 60)
				synthB.NoteOff(0, 64)
				eagerB.NoteOff(0, 64)
				relAL, relAR := make([]float32, total), make([]float32, total)
				relBL, relBR := make([]float32, total), make([]float32, total)
				relWAL, relWAR := make([]float32, total), make([]float32, total)
				relWBL, relWBR := make([]float32, total), make([]float32, total)
				oa, errA := synthA.RenderChecked(relAL, relAR)
				ob, errB := synthB.RenderChecked(relBL, relBR)
				c.Check(errA == nil && oa == total && errB == nil && ob == total, "release render A=%d/%v B=%d/%v", oa, errA, ob, errB)
				eagerA.Render(relWAL, relWAR)
				eagerB.Render(relWBL, relWBR)
				comparePCM(c, "release A", relAL, relAR, relWAL, relWAR)
				comparePCM(c, "release B", relBL, relBR, relWBL, relWBR)
			}
		}

		// ---- The legacy Render must produce identical audio when the paged
		// source never fails.
		{
			settings := testSettings(37)
			wantL, wantR := renderEager(t, eager, []int32{60, 67}, 777, settings)
			src := newSpanReader(data)
			sf := mustPaged(t, src, 5, 2)
			synth, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "legacy Render synth: %v", err)
			if err == nil {
				synth.NoteOn(0, 60, 100)
				synth.NoteOn(0, 67, 100)
				gotL, gotR := make([]float32, 777), make([]float32, 777)
				synth.Render(gotL, gotR)
				comparePCM(c, "legacy Render", gotL, gotR, wantL, wantR)
				energyOf(c, "legacy Render", gotL, gotR)

				// The eager Synthesizer also uses Render as before.
				eagerSynth, _ := m.NewSynthesizer(eager, settings)
				eagerSynth.NoteOn(0, 60, 100)
				eagerSynth.NoteOn(0, 67, 100)
				eagerGotL, eagerGotR := make([]float32, 777), make([]float32, 777)
				eagerSynth.Render(eagerGotL, eagerGotR)
				comparePCM(c, "eager Render", eagerGotL, eagerGotR, wantL, wantR)
			}
		}

		// ---- Exact read spans, repeat hits, last page and stats.
		{
			// A no-loop voice that walks a 138-sample pool whose final page
			// holds two real samples. With pageFrames=4 and a full cache every
			// page is requested exactly once, at its absolute sample offset. The
			// interpolation point at index 135 lives on page 33, so that page is
			// fetched with its real two samples plus the point at index 136;
			// page 34 is truly partial.
			const pageFrames = 4
			tailSamples := synthesisSamples(138)
			tailFont := buildFont(fontspec{
				samples: tailSamples,
				sampleDefs: []sampledef{{
					name: "Walk", start: 0, end: 137, startLoop: 2, endLoop: 6, rate: 22050,
				}},
				instruments: []instrumentdef{{sampleID: 0, sampleMode: 0}},
			})
			tailOff, tailBytes := locateSmpl(t, tailFont)
			tailTotal := tailBytes / 2
			tailLastSamples := int(tailTotal % int64(pageFrames))
			c.Check(tailBytes == 276 && tailLastSamples == 2, "tail fixture: bytes=%d last=%d", tailBytes, tailLastSamples)
			lastFullPage := int((tailTotal - 1) / int64(pageFrames))
			lastPageBytes := (tailTotal - int64(lastFullPage*pageFrames)) * 2
			pagesFetched := lastFullPage + 1

			src := newSpanReader(tailFont)
			sf := mustPaged(t, src, pageFrames, 2)
			src.spans = nil // ignore metadata reads during load
			synth, err := m.NewSynthesizer(sf, testSettings(8))
			c.Check(err == nil, "walk synth: %v", err)
			if err != nil {
				return
			}
			synth.NoteOn(0, 60, 100) // ratio 1, one sample per frame
			frames := 144
			left, right := make([]float32, frames), make([]float32, frames)
			n, err := synth.RenderChecked(left, right)
			c.Check(err == nil && n == frames, "walk render: %d %v", n, err)
			energyOf(c, "walk output", left, right)

			c.Check(len(src.spans) == pagesFetched, "walk made %d reads, want %d", len(src.spans), pagesFetched)
			for page := 0; page < pagesFetched; page++ {
				wantOff := tailOff + int64(page*pageFrames*2)
				wantSize := int64(pageFrames * 2)
				if page == lastFullPage {
					wantSize = lastPageBytes
				}
				if page >= len(src.spans) {
					c.Check(false, "missing read for page %d", page)
					continue
				}
				got := src.spans[page]
				c.Check(got.off == wantOff && got.size == wantSize,
					"page %d read at %d+%d, want %d+%d", page, got.off, got.size, wantOff, wantSize)
			}
			resident, capacity, loads := sf.SampleCacheStats()
			c.Check(resident == 2 && capacity == 2, "walk stats %d/%d", resident, capacity)
			c.Check(loads == uint64(pagesFetched), "walk loads=%d, want %d (each page loaded once)", loads, pagesFetched)
			readsSinceLoad := int64(0)
			for _, span := range src.spans {
				if span.size > 0 {
					readsSinceLoad++
				}
			}
			c.Check(readsSinceLoad == int64(pagesFetched), "read call count %d, want %d", readsSinceLoad, pagesFetched)
		}
		{
			// A loop that fits inside one page is a pure hit on later blocks:
			// no I/O, no new load, exactly one resident page.
			const pageFrames = 8
			loopFont := buildFont(fontspec{
				samples: synthesisSamples(21),
				sampleDefs: []sampledef{{
					name: "Loop", start: 0, end: 20, startLoop: 1, endLoop: 7, rate: 22050,
				}},
				instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
			})
			src := newSpanReader(loopFont)
			sf := mustPaged(t, src, pageFrames, 3)
			synth, err := m.NewSynthesizer(sf, testSettings(64))
			c.Check(err == nil, "loop synth: %v", err)
			if err != nil {
				return
			}
			synth.NoteOn(0, 60, 100)
			left, right := make([]float32, 64), make([]float32, 64)
			n, err := synth.RenderChecked(left, right)
			c.Check(err == nil && n == 64, "loop render: %d %v", n, err)
			readsAfterFirst := atomic.LoadInt64(&src.reads)
			resident, capacity, loads := sf.SampleCacheStats()
			c.Check(resident == 1 && capacity == 3 && loads == 1, "loop stats after first block %d/%d/%d", resident, capacity, loads)
			for block := 0; block < 6; block++ {
				n, err = synth.RenderChecked(left, right)
				c.Check(err == nil && n == 64, "loop block %d: %d %v", block, n, err)
			}
			c.Check(atomic.LoadInt64(&src.reads) == readsAfterFirst, "loop hits performed I/O (%d -> %d)", readsAfterFirst, atomic.LoadInt64(&src.reads))
			resident, capacity, loads = sf.SampleCacheStats()
			c.Check(resident == 1 && capacity == 3 && loads == 1, "loop stats after hits %d/%d/%d", resident, capacity, loads)
		}
	})
}

// ---------------------------------------------------------------------------
// TestPagedFontFailure
// ---------------------------------------------------------------------------

const sentinel32 = float32(-9876.5)

func TestPagedFontFailure(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		samples := synthesisSamples(141)
		defs := []sampledef{{
			name:      "Lead",
			start:     0,
			end:       uint32(len(samples) - 1),
			startLoop: 19,
			endLoop:   97,
			rate:      22050,
		}}
		data := buildFont(fontspec{
			samples:     samples,
			sampleDefs:  defs,
			instruments: []instrumentdef{{sampleID: 0, sampleMode: 1}},
		})
		smplOff, _ := locateSmpl(t, data)
		settings := testSettings(16)
		eager := mustEager(t, data)

		cases := []struct {
			name string
			page int
			set  func(*spanReader, int64)
		}{
			{"short read", 6, func(r *spanReader, off int64) { r.shortAt = off }},
			{"custom error", 10, func(r *spanReader, off int64) { r.failAt = off; r.failErr = errors.New("injected disk failure") }},
		}
		for _, tc := range cases {
			failAt := smplOff + int64(tc.page*4*2)
			src := newSpanReader(data)
			tc.set(src, failAt)

			sf := mustPaged(t, src, 4, 2)
			synth, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "%s: synth: %v", tc.name, err)
			if err != nil {
				continue
			}
			synth.NoteOn(0, 60, 100)

			const frames = 64
			left := make([]float32, frames)
			right := make([]float32, frames)
			for i := range left {
				left[i] = sentinel32
				right[i] = sentinel32
			}

			n, err := synth.RenderChecked(left, right)
			c.Check(err != nil, "%s: expected an error", tc.name)
			c.Check(n > 0 && n < frames, "%s: delivered %d frames, want a partial prefix", tc.name, n)
			if n > 0 {
				wantL, wantR := renderEager(t, eager, []int32{60}, frames, settings)
				comparePCM(c, tc.name+" delivered prefix", left[:n], right[:n], wantL[:n], wantR[:n])
			}
			for i := n; i < frames; i++ {
				c.Check(left[i] == sentinel32 && right[i] == sentinel32, "%s: unwritten frame %d changed: %v/%v", tc.name, i, left[i], right[i])
			}

			// Sticky failure: no I/O, same reason, survives Reset.
			readsBefore := atomic.LoadInt64(&src.reads)
			l2, r2 := make([]float32, 20), make([]float32, 20)
			n2, err2 := synth.RenderChecked(l2, r2)
			c.Check(n2 == 0 && err2 == err, "%s: sticky call n=%d err=%v (want the same error)", tc.name, n2, err2)
			c.Check(atomic.LoadInt64(&src.reads) == readsBefore, "%s: sticky call performed I/O", tc.name)

			synth.Reset()
			l2[0], r2[0] = sentinel32, sentinel32
			n3, err3 := synth.RenderChecked(l2, r2)
			c.Check(n3 == 0 && err3 == err, "%s: Reset must not clear the failure: n=%d err=%v", tc.name, n3, err3)
			c.Check(l2[0] == sentinel32 && r2[0] == sentinel32, "%s: failed render wrote output", tc.name)

			// Render panics with the same error instead of hiding it.
			panicked := func() (got interface{}) {
				defer func() { got = recover() }()
				synth.Render(l2, r2)
				return nil
			}()
			c.Check(panicked != nil, "%s: Render must panic on a source failure", tc.name)
			if e, ok := panicked.(error); ok {
				c.Check(e.Error() == err.Error(), "%s: panic error %q, want %q", tc.name, e.Error(), err.Error())
			} else {
				c.Check(false, "%s: Render panic value %T is not an error", tc.name, panicked)
			}

			// The failed page is not resident.
			resident, capacity, _ := sf.SampleCacheStats()
			c.Check(resident <= capacity, "%s: resident %d capacity %d", tc.name, resident, capacity)
			failedPageRead := false
			for _, span := range src.spans {
				if span.off == failAt && span.size == 8 {
					failedPageRead = true
				}
			}
			c.Check(failedPageRead, "%s: the failing page was never requested", tc.name)

			// Another synthesizer on a fresh source is unaffected and can load
			// the very page that failed here.
			otherSrc := newSpanReader(data)
			otherSf := mustPaged(t, otherSrc, 4, 2)
			other, err := m.NewSynthesizer(otherSf, settings)
			c.Check(err == nil, "%s: other synth: %v", tc.name, err)
			if err == nil {
				other.NoteOn(0, 60, 100)
				oL, oR := make([]float32, frames), make([]float32, frames)
				on, oerr := other.RenderChecked(oL, oR)
				c.Check(oerr == nil && on == frames, "%s: a different synthesizer must not inherit the failure: n=%d err=%v", tc.name, on, oerr)
				wantL, wantR := renderEager(t, eager, []int32{60}, frames, settings)
				comparePCM(c, tc.name+" unaffected synthesizer", oL, oR, wantL, wantR)
			}
		}

		// Frames already synthesized into the pending block are delivered
		// before the error from the next block, and the failed block is not
		// written.
		{
			src := newSpanReader(data)
			sf := mustPaged(t, src, 4, 1)
			s, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "pending synth: %v", err)
			if err == nil {
				s.NoteOn(0, 60, 100)
				wantL, wantR := renderEager(t, eager, []int32{60}, 16, settings)
				preL, preR := make([]float32, 9), make([]float32, 9)
				preN, preErr := s.RenderChecked(preL, preR)
				c.Check(preN == 9 && preErr == nil, "pending prefix: %d %v", preN, preErr)
				comparePCM(c, "pending prefix", preL, preR, wantL[:9], wantR[:9])

				// The prefix loaded up to page 4; the pending block then needs
				// page 5, which we make fail.
				src.failAt = smplOff + 5*4*2
				src.failErr = errors.New("pending block failure")
				nextL, nextR := make([]float32, 16), make([]float32, 16)
				for i := range nextL {
					nextL[i] = sentinel32
					nextR[i] = sentinel32
				}
				n, err := s.RenderChecked(nextL, nextR)
				c.Check(err != nil, "pending block: expected an error")
				c.Check(n >= 0 && n < 16, "pending block: n=%d", n)
				// The frames still owed from the 16-frame block are delivered
				// and match eager frames 9..16 (the rest of the block).
				wantL2, wantR2 := renderEager(t, eager, []int32{60}, 32, settings)
				comparePCM(c, "pending delivered", nextL[:n], nextR[:n], wantL2[9:9+n], wantR2[9:9+n])
				c.Check(n == 7, "pending delivered %d frames, want the remaining 7 of the block", n)
				for i := n; i < 16; i++ {
					c.Check(nextL[i] == sentinel32 && nextR[i] == sentinel32, "pending: unwritten frame %d changed", i)
				}
			}
		}

		// Unequal buffer lengths fail before any state change or I/O.
		{
			src := newSpanReader(data)
			sf := mustPaged(t, src, 4, 2)
			synth, _ := m.NewSynthesizer(sf, settings)
			synth.NoteOn(0, 60, 100)
			left := make([]float32, 32)
			right := make([]float32, 31)
			for i := range left {
				left[i] = sentinel32
				if i < len(right) {
					right[i] = sentinel32
				}
			}
			readsBefore := atomic.LoadInt64(&src.reads)
			n, err := synth.RenderChecked(left, right)
			c.Check(n == 0 && err != nil, "unequal buffers: n=%d err=%v", n, err)
			for i := range left {
				c.Check(left[i] == sentinel32, "unequal buffers changed left[%d]", i)
			}
			for i := range right {
				c.Check(right[i] == sentinel32, "unequal buffers changed right[%d]", i)
			}
			c.Check(atomic.LoadInt64(&src.reads) == readsBefore, "unequal buffers performed I/O")
			okL, okR := make([]float32, 32), make([]float32, 32)
			n, err = synth.RenderChecked(okL, okR)
			c.Check(n == 32 && err == nil, "valid render after length error: n=%d err=%v", n, err)
		}
	})
}

// ---------------------------------------------------------------------------
// A synthetically large pool must not grow load or cache memory
// ---------------------------------------------------------------------------

func TestPagedFontVirtualPool(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		samples := synthesisSamples(64)
		pools := []struct {
			name  string
			total int64
		}{{"1M samples", 1 << 20}, {"64M samples", 1 << 26}}

		for _, pool := range pools {
			font := buildVirtualFont(samples, pool.total)
			src := &countingReaderAt{v: font}
			sf, err := m.NewSoundFontReaderAt(src, font.size, 16, 4)
			c.Check(err == nil, "%s: load: %v", pool.name, err)
			if err != nil {
				continue
			}
			c.Check(src.smplBytes == 0, "%s: load read %d smpl bytes", pool.name, src.smplBytes)
			c.Check(sf.WaveData == nil, "%s: WaveData must stay nil", pool.name)

			resident, capacity, loads := sf.SampleCacheStats()
			c.Check(resident == 0 && capacity == 4 && loads == 0, "%s: fresh stats %d/%d/%d", pool.name, resident, capacity, loads)

			settings := testSettings(16)
			synth, err := m.NewSynthesizer(sf, settings)
			c.Check(err == nil, "%s: synth: %v", pool.name, err)
			if err != nil {
				continue
			}
			synth.NoteOn(0, 60, 100)
			left, right := make([]float32, 300), make([]float32, 300)
			n, err := synth.RenderChecked(left, right)
			c.Check(err == nil && n == 300, "%s: render n=%d err=%v", pool.name, n, err)
			energyOf(c, pool.name+" virtual output", left, right)

			resident, capacity, loads = sf.SampleCacheStats()
			c.Check(capacity == 4 && resident <= 4, "%s: stats %d/%d loads=%d", pool.name, resident, capacity, loads)
			c.Check(loads <= 8, "%s: %d loads for capacity 4 and a 300-frame render", pool.name, loads)
			// The render reads only the pages it needs, not the pool.
			c.Check(src.smplBytes < 1<<16, "%s: render read %d sample bytes", pool.name, src.smplBytes)

			// The cache is capped at maxPages pages no matter how long the
			// pool is, and the loader never materialises the pool.
			c.Check(resident <= capacity && capacity == 4, "%s: cache is not bounded by maxPages", pool.name)
			c.Check(loads >= uint64(resident), "%s: loads %d below resident %d", pool.name, loads, resident)
		}
	})
}

type countingReaderAt struct {
	v         *virtualFontHeader
	smplBytes int64
	reads     int64
}

func (r *countingReaderAt) ReadAt(p []byte, off int64) (int, error) {
	atomic.AddInt64(&r.reads, 1)
	lo, hi := off, off+int64(len(p))
	if lo < r.v.smplOff {
		lo = r.v.smplOff
	}
	if hi > r.v.smplOff+r.v.smplBytes {
		hi = r.v.smplOff + r.v.smplBytes
	}
	if hi > lo {
		atomic.AddInt64(&r.smplBytes, hi-lo)
	}
	return r.v.ReadAt(p, off)
}
