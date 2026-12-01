package main

import (
	"bytes"
	"encoding/hex"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/Eyevinn/mp4ff/avc"
	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
	"github.com/Eyevinn/mp4ff/task_support/taskcheck"
)

// decodeTestMP4 decodes a written MP4 file independently from the mux path.
func decodeTestMP4(t *testing.T, path string) *mp4.File {
	t.Helper()
	fd, err := os.Open(path)
	if err != nil {
		t.Fatalf("open %s: %v", path, err)
	}
	defer fd.Close()
	f, err := mp4.DecodeFile(fd)
	if err != nil {
		t.Fatalf("decode %s: %v", path, err)
	}
	if f.Moov == nil || len(f.Moov.Traks) != 1 {
		t.Fatalf("expected one track in %s", path)
	}
	return f
}

func testVSE(t *testing.T, f *mp4.File) *mp4.VisualSampleEntryBox {
	t.Helper()
	vse, ok := f.Moov.Trak.Mdia.Minf.Stbl.Stsd.Children[0].(*mp4.VisualSampleEntryBox)
	if !ok {
		t.Fatal("first sample entry is not a VisualSampleEntryBox")
	}
	return vse
}

func testSgpd(t *testing.T, f *mp4.File, grouping string) *mp4.SgpdBox {
	t.Helper()
	stbl := f.Moov.Trak.Mdia.Minf.Stbl
	for _, box := range stbl.Sgpds {
		if box.GroupingType == grouping {
			return box
		}
	}
	t.Fatalf("no %s sample group found", grouping)
	return nil
}

// readTrackSamples reads every sample payload of the single track directly
// from the file, independently of the muxer's own in-memory structures.
func readTrackSamples(t *testing.T, f *mp4.File, path string) [][]byte {
	t.Helper()
	trak := f.Moov.Trak
	nr := trak.GetNrSamples()
	ranges, err := trak.GetRangesForSampleInterval(1, nr)
	if err != nil {
		t.Fatalf("sample ranges: %v", err)
	}
	fd, err := os.Open(path)
	if err != nil {
		t.Fatalf("open %s: %v", path, err)
	}
	defer fd.Close()
	var out [][]byte
	sampleNr := uint32(1)
	for _, dr := range ranges {
		buf := make([]byte, dr.Size)
		n, err := fd.ReadAt(buf, int64(dr.Offset))
		if err != nil && err.Error() != "EOF" {
			t.Fatalf("read at %d: %v", dr.Offset, err)
		}
		if n != len(buf) {
			t.Fatalf("short read at %d: %d/%d", dr.Offset, n, len(buf))
		}
		offset := 0
		for uint32(offset) < uint32(len(buf)) {
			size := trak.Mdia.Minf.Stbl.Stsz.GetSampleSize(int(sampleNr))
			if offset+int(size) > len(buf) {
				t.Fatalf("sample %d extends past chunk", sampleNr)
			}
			sample := make([]byte, size)
			copy(sample, buf[offset:offset+int(size)])
			out = append(out, sample)
			offset += int(size)
			sampleNr++
		}
	}
	return out
}

// nalsOfSamples flattens every sample to its ordered length-prefixed NAL units.
func nalsOfSamples(t *testing.T, samples [][]byte) [][]byte {
	t.Helper()
	var all [][]byte
	for _, s := range samples {
		all = append(all, lengthPrefixedNals(t, s)...)
	}
	return all
}

func naluLayerCounts(t *testing.T, samples [][]byte) map[byte]int {
	t.Helper()
	counts := map[byte]int{}
	for _, nalu := range nalsOfSamples(t, samples) {
		counts[hevc.GetNaluLayerID(nalu[:2])]++
	}
	return counts
}

func naluLayerTypeCounts(t *testing.T, samples [][]byte) map[byte]map[hevc.NaluType]int {
	t.Helper()
	counts := map[byte]map[hevc.NaluType]int{}
	for _, nalu := range nalsOfSamples(t, samples) {
		hdr := hevc.ParseNaluHeader(nalu[:2])
		if counts[hdr.LayerID] == nil {
			counts[hdr.LayerID] = map[hevc.NaluType]int{}
		}
		counts[hdr.LayerID][hdr.Type]++
	}
	return counts
}

// splitAnnexBNalus extracts Annex B NAL units for the missing-layer error case.
func splitAnnexBNalus(data []byte) [][]byte {
	return avc.ExtractNalusFromByteStream(data)
}

func mustHex(t *testing.T, h string) []byte {
	t.Helper()
	b, err := hex.DecodeString(h)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func containsByte(haystack []byte, needle byte) bool {
	for _, b := range haystack {
		if b == needle {
			return true
		}
	}
	return false
}

// TestNoBaseLayerRejection covers the guard for an operating point whose
// necessary layers omit nuh_layer_id 0, which the tool does not support.
func TestNoBaseLayerRejection(t *testing.T) {
	stream := generateSyntheticStream(t)
	vps, err := hevc.ParseVPSNALUnit(stream.vps)
	if err != nil {
		t.Fatalf("parse VPS: %v", err)
	}
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A synthetic operating point that references only enhancement layers.
		noBase := &hevc.OperatingPoint{
			OLSIdx:      9,
			LayerSetIdx: 1,
			Layers: []hevc.OLSLayer{
				{NuhLayerID: 2, VpsLayerIdx: 1, IsOutputLayer: true, IsNecessaryLayer: true},
			},
		}
		inp := &mvhevcInput{vps: vps}
		err := applyOperatingPoint(inp, noBase)
		c.Check(err != nil && strings.Contains(err.Error(), "base layer"),
			"operating point without base layer 0 rejected, got %v", err)
		c.Check(inp.olsSelection == nil, "no projection state is stored on rejection")
	})
}

// configLayerIDs returns the distinct nuh_layer_id values of config NAL units.
func configLayerIDs(t *testing.T, nalus [][]byte) []byte {
	t.Helper()
	seen := map[byte]bool{}
	var out []byte
	for _, nalu := range nalus {
		id := hevc.GetNaluLayerID(nalu[:2])
		if !seen[id] {
			seen[id] = true
			out = append(out, id)
		}
	}
	return out
}

// ptlLevels extracts the general level idc values of the oinf PTL records.
func ptlLevels(e *mp4.OinfSampleGroupEntry) []byte {
	var out []byte
	for _, p := range e.ProfileTierLevels {
		out = append(out, p.GeneralLevelIDC)
	}
	return out
}

// TestOperatingPointMapping verifies the four index spaces are kept apart:
// VPS OLS number, layer-set number, VPS layer position and nuh_layer_id.
func TestOperatingPointMapping(t *testing.T) {
	stream := generateSyntheticStream(t)
	vps, err := hevc.ParseVPSNALUnit(stream.vps)
	if err != nil {
		t.Fatalf("parse generated VPS: %v", err)
	}

	taskcheck.Run(t, func(c *taskcheck.C) {
		c.Check(vps.GetNumLayers() == 4, "VPS has 4 layers, got %d", vps.GetNumLayers())
		c.Check(vps.GetNumViews() == 4, "VPS has 4 views, got %d", vps.GetNumViews())
		c.Check(vps.Extension.NumOutputLayerSets == 7, "VPS has 7 OLSs, got %d",
			vps.Extension.NumOutputLayerSets)
		// The additional OLSs 5 and 6 both reuse layer set 1, while OLS 1 uses its own.
		c.Check(vps.Extension.OlsLayerSetIdx[1] == 1, "OLS 1 maps to layer set 1")
		c.Check(vps.Extension.OlsLayerSetIdx[5] == 1, "OLS 5 maps to reused layer set 1, got %d",
			vps.Extension.OlsLayerSetIdx[5])
		c.Check(vps.Extension.OlsLayerSetIdx[6] == 1, "OLS 6 maps to reused layer set 1, got %d",
			vps.Extension.OlsLayerSetIdx[6])
		// nuh_layer_id values are non-contiguous and distinct from VPS positions.
		c.Check(vps.Extension.LayerIdInNuh[1] == 2, "VPS position 1 is nuh_layer_id 2")
		c.Check(vps.Extension.LayerIdInNuh[2] == 5, "VPS position 2 is nuh_layer_id 5")
		c.Check(vps.Extension.LayerIdInNuh[3] == 7, "VPS position 3 is nuh_layer_id 7")

		// OLS 3 references a layer set that also contains the side branch layer 5,
		// but only layer 7 is displayed: the necessary closure is 0, 2 and 7, so
		// the unrelated layer 5 must not be carried even though it is in the set.
		op3, err := vps.GetOperatingPoint(3)
		c.Check(err == nil, "resolve OLS 3: %v", err)
		if err == nil {
			c.Check(op3.LayerSetIdx == 3, "OLS 3 references layer set 3, got %d", op3.LayerSetIdx)
			c.Check(len(op3.Layers) == 4, "OLS 3 layer set still lists all four layers, got %d",
				len(op3.Layers))
			necessary3 := op3.NecessaryLayerIDs()
			c.Check(len(necessary3) == 3, "OLS 3 keeps 3 necessary layers, got %d", len(necessary3))
			c.Check(containsByte(necessary3, 0), "OLS 3 keeps layer 0")
			c.Check(containsByte(necessary3, 2), "OLS 3 keeps layer 2")
			c.Check(containsByte(necessary3, 7), "OLS 3 keeps display layer 7")
			c.Check(!containsByte(necessary3, 5), "OLS 3 drops unrelated layer 5")
			outputs := op3.OutputLayerIDs()
			c.Check(len(outputs) == 1 && outputs[0] == 7, "OLS 3 displays only layer 7, got %v", outputs)
		}

		// OLS 4 is the clean form of the same picture: layer set {0,2,7}, display
		// layer 7, decode layers 0 and 2.
		op4, err := vps.GetOperatingPoint(4)
		c.Check(err == nil, "resolve OLS 4: %v", err)
		if err == nil {
			necessary4 := op4.NecessaryLayerIDs()
			c.Check(op4.LayerSetIdx == 4, "OLS 4 references layer set 4, got %d", op4.LayerSetIdx)
			c.Check(len(necessary4) == 3, "OLS 4 keeps three decoding layers, got %d", len(necessary4))
			c.Check(containsByte(necessary4, 0) && containsByte(necessary4, 2) &&
				containsByte(necessary4, 7), "OLS 4 carries 0, 2 and 7")
			c.Check(!containsByte(necessary4, 5), "OLS 4 never carries layer 5")
			c.Check(len(op4.OutputLayerIDs()) == 1 && op4.OutputLayerIDs()[0] == 7,
				"OLS 4 displays only layer 7")
		}

		// OLS 2 displays layer 5 over the branch that needs 0 and 2, never 7.
		op2, err := vps.GetOperatingPoint(2)
		c.Check(err == nil, "resolve OLS 2: %v", err)
		if err == nil {
			necessary2 := op2.NecessaryLayerIDs()
			c.Check(len(necessary2) == 3, "OLS 2 keeps 3 layers, got %d", len(necessary2))
			c.Check(!containsByte(necessary2, 7), "OLS 2 must not carry unrelated layer 7")
			c.Check(containsByte(op2.OutputLayerIDs(), 5), "OLS 2 displays layer 5")
		}

		// The two OLSs sharing layer set 1 differ in display layers, necessary
		// layers and PTL index.
		op1, err := vps.GetOperatingPoint(1)
		c.Check(err == nil, "resolve OLS 1: %v", err)
		op5, err := vps.GetOperatingPoint(5)
		c.Check(err == nil, "resolve OLS 5: %v", err)
		op6, err := vps.GetOperatingPoint(6)
		c.Check(err == nil, "resolve OLS 6: %v", err)
		if err == nil {
			c.Check(op1.LayerSetIdx == 1 && op5.LayerSetIdx == 1 && op6.LayerSetIdx == 1,
				"OLS 1, 5 and 6 share layer set 1")
			c.Check(len(op1.OutputLayerIDs()) == 1 && op1.OutputLayerIDs()[0] == 2,
				"OLS 1 displays only layer 2, got %v", op1.OutputLayerIDs())
			c.Check(len(op1.NecessaryLayerIDs()) == 2, "OLS 1 needs both layers 0 and 2")
			c.Check(len(op5.OutputLayerIDs()) == 2, "OLS 5 displays both layers, got %d",
				len(op5.OutputLayerIDs()))
			// OLS 6 shows only the base view: layer 2 stays in the layer set but is
			// neither displayed nor necessary, and the PTL index differs.
			c.Check(len(op6.OutputLayerIDs()) == 1 && op6.OutputLayerIDs()[0] == 0,
				"OLS 6 displays only layer 0, got %v", op6.OutputLayerIDs())
			c.Check(len(op6.NecessaryLayerIDs()) == 1 && op6.NecessaryLayerIDs()[0] == 0,
				"OLS 6 keeps only the base layer as necessary")
			c.Check(op6.Layers[0].ProfileTierLevelIdx == 0,
				"OLS 6 uses the base PTL index 0, got %d", op6.Layers[0].ProfileTierLevelIdx)
			c.Check(op1.Layers[1].ProfileTierLevelIdx == 1,
				"OLS 1 uses the extension PTL index 1 for layer 2")
		}

		// Invalid OLS numbers are rejected.
		_, err = vps.GetOperatingPoint(7)
		c.Check(err != nil && strings.Contains(err.Error(), "out of range"),
			"OLS 7 rejected, got %v", err)
		_, err = vps.GetOperatingPoint(-1)
		c.Check(err != nil, "negative OLS rejected, got %v", err)

		// A single-layer VPS exposes no selectable operating point.
		single, err := hevc.ParseVPSNALUnit(mustHex(t,
			"40010c01ffff016000000300900000030000030078959809"))
		c.Check(err == nil, "parse single-layer VPS: %v", err)
		_, err = single.GetOperatingPoint(0)
		c.Check(err != nil, "single-layer VPS rejects operating-point selection")
	})

	// The numLayerSets == 2 form: an additional OLS omits
	// layer_set_idx_for_ols_minus1 and the parser must infer layer set 1.
	t.Run("twoLayerSetsInferredOLS", func(t *testing.T) {
		taskcheck.Run(t, func(c *taskcheck.C) {
			vps2, err := hevc.ParseVPSNALUnit(buildTwoLayerSetVPS(t))
			c.Check(err == nil, "parse two-layer-set VPS: %v", err)
			if err != nil {
				return
			}
			c.Check(vps2.GetNumLayers() == 2, "two layers, got %d", vps2.GetNumLayers())
			c.Check(vps2.Extension.NumOutputLayerSets == 3, "three OLSs, got %d",
				vps2.Extension.NumOutputLayerSets)
			c.Check(vps2.Extension.OlsLayerSetIdx[1] == 1, "OLS 1 maps to layer set 1")
			c.Check(vps2.Extension.OlsLayerSetIdx[2] == 1,
				"OLS 2 infers layer set 1 when numLayerSets is 2, got %d",
				vps2.Extension.OlsLayerSetIdx[2])
			op1, err := vps2.GetOperatingPoint(1)
			c.Check(err == nil, "resolve OLS 1: %v", err)
			op2, err := vps2.GetOperatingPoint(2)
			c.Check(err == nil, "resolve OLS 2: %v", err)
			if err == nil {
				c.Check(len(op1.OutputLayerIDs()) == 1 && op1.OutputLayerIDs()[0] == 1,
					"OLS 1 displays layer 1 only")
				c.Check(len(op2.OutputLayerIDs()) == 2, "OLS 2 displays both layers, got %d",
					len(op2.OutputLayerIDs()))
				// Both OLSs keep both layers as necessary (layer 1 depends on 0).
				c.Check(len(op1.NecessaryLayerIDs()) == 2, "OLS 1 decodes both layers")
				c.Check(len(op2.NecessaryLayerIDs()) == 2, "OLS 2 decodes both layers")
				// PTL indices come from the one-bit per-necessary-layer signalling.
				c.Check(op1.Layers[0].ProfileTierLevelIdx == 0 &&
					op1.Layers[1].ProfileTierLevelIdx == 1,
					"OLS 1 PTL indices are retained (0,1), got (%d,%d)",
					op1.Layers[0].ProfileTierLevelIdx, op1.Layers[1].ProfileTierLevelIdx)
			}
		})
	})
}

// TestOperatingPointPayload checks Annex B muxing with -ols: real NAL bytes,
// AU ownership of prefix/suffix SEI, multi-slice preservation and configs.
func TestOperatingPointPayload(t *testing.T) {
	stream := generateSyntheticStream(t)
	annexBPath := filepath.Join(t.TempDir(), "synthetic.hevc")
	if err := os.WriteFile(annexBPath, stream.annexB, 0o644); err != nil {
		t.Fatal(err)
	}

	taskcheck.Run(t, func(c *taskcheck.C) {
		// First mux OLS 5 (both views, layers 0 and 2).
		fullOut := filepath.Join(t.TempDir(), "ols5.mp4")
		var buf bytes.Buffer
		err := run([]string{appName, "add", "-fps", "30", "-ols", "5", annexBPath, fullOut}, &buf)
		c.Check(err == nil, "mux OLS 5: %v", err)
		c.Check(strings.Contains(buf.String(), "Operating point 5 selected"),
			"selection logged, got: %s", buf.String())

		full := decodeTestMP4(t, fullOut)
		fullSamples := readTrackSamples(t, full, fullOut)
		c.Check(len(fullSamples) == stream.picCount, "OLS 5 keeps %d AUs, got %d",
			stream.picCount, len(fullSamples))
		fullCounts := naluLayerCounts(t, fullSamples)
		logLayerCounts(t, "OLS 5 (layers 0,2)", fullSamples)
		c.Check(len(fullCounts) == 2, "OLS 5 carries exactly two layers, got %d", len(fullCounts))
		c.Check(fullCounts[0] > 0 && fullCounts[2] > 0, "OLS 5 carries layers 0 and 2")
		c.Check(fullCounts[5] == 0 && fullCounts[7] == 0, "OLS 5 dropped layers 5 and 7")

		// Select OLS 3 from Annex B: its layer set also contains layer 5, but only
		// layer 7 is displayed and the necessary closure is 0, 2 and 7, so layer 5
		// must be dropped as an unrelated side branch.
		smallOut := filepath.Join(t.TempDir(), "ols3.mp4")
		buf.Reset()
		err = run([]string{appName, "add", "-fps", "30", "-ols", "3", annexBPath, smallOut}, &buf)
		c.Check(err == nil, "mux OLS 3: %v", err)
		small := decodeTestMP4(t, smallOut)
		smallSamples := readTrackSamples(t, small, smallOut)
		logLayerCounts(t, "OLS 3 (layers 0,2,7; display 7, side branch 5 dropped)", smallSamples)
		c.Check(len(smallSamples) == stream.picCount, "OLS 3 keeps every AU, got %d", len(smallSamples))
		smallCounts := naluLayerCounts(t, smallSamples)
		c.Check(len(smallCounts) == 3, "OLS 3 carries three layers, got %d (%v)",
			len(smallCounts), smallCounts)
		c.Check(smallCounts[0] > 0 && smallCounts[2] > 0 && smallCounts[7] > 0,
			"OLS 3 retains display layer 7 and dependency layers 0 and 2")
		c.Check(smallCounts[5] == 0, "OLS 3 drops the unrelated layer 5 in the same layer set")

		// Each AU keeps two slices per retained layer and its own prefix/suffix SEI.
		typeCounts := naluLayerTypeCounts(t, smallSamples)
		for _, layer := range []byte{0, 2, 7} {
			c.Check(typeCounts[layer][hevc.NALU_SEI_PREFIX] == stream.picCount,
				"layer %d keeps one prefix SEI per AU", layer)
			c.Check(typeCounts[layer][hevc.NALU_SEI_SUFFIX] == stream.picCount,
				"layer %d keeps one suffix SEI per AU", layer)
			c.Check(typeCounts[layer][hevc.NALU_TRAIL_R]+typeCounts[layer][hevc.NALU_IDR_W_RADL] ==
				2*stream.picCount, "layer %d keeps two slices per AU", layer)
		}

		// AU ownership: the base prefix SEI payload of picture p is 0xB0+p at the
		// fixed offset after header(2)+payloadType(1)+payloadSize(1); the final
		// byte is the RBSP stop bit, not the payload.
		const seiPayloadOffset = 4
		firstAU := lengthPrefixedNals(t, smallSamples[0])
		var firstPrefixTag byte = 0xff
		firstPrefixFound := false
		for _, nalu := range firstAU {
			hdr := hevc.ParseNaluHeader(nalu[:2])
			if hdr.Type == hevc.NALU_SEI_PREFIX && hdr.LayerID == 0 {
				firstPrefixTag = nalu[seiPayloadOffset]
				firstPrefixFound = true
			}
		}
		c.Check(firstPrefixFound && firstPrefixTag == 0xB0,
			"first AU owns its base prefix SEI (tag 0xB0), found=%v tag=0x%x",
			firstPrefixFound, firstPrefixTag)
		lastAU := lengthPrefixedNals(t, smallSamples[stream.picCount-1])
		var lastPrefixTag byte = 0xff
		lastPrefixFound := false
		for _, nalu := range lastAU {
			hdr := hevc.ParseNaluHeader(nalu[:2])
			if hdr.Type == hevc.NALU_SEI_PREFIX && hdr.LayerID == 0 {
				lastPrefixTag = nalu[seiPayloadOffset]
				lastPrefixFound = true
			}
		}
		c.Check(lastPrefixFound && lastPrefixTag == 0xB0+byte(stream.picCount-1),
			"last AU prefix SEI stays with its picture and is not carried over, tag=0x%x", lastPrefixTag)
		// The EOS stays at the end of the last AU and never moves across a boundary.
		var hasEOS bool
		for _, nalu := range lastAU {
			if hevc.GetNaluType(nalu[0]) == hevc.NALU_EOS {
				hasEOS = true
			}
		}
		c.Check(hasEOS, "EOS remains inside the last AU")

		// Surviving NAL bytes are identical to the source Annex B NAL units. The
		// reference set is extracted from the byte stream independently, so its
		// AUD/EOS bytes use the same no-trailing-zeros convention as the muxer.
		sourceSet := map[string]bool{}
		for _, nalu := range avc.ExtractNalusFromByteStream(stream.annexB) {
			sourceSet[string(nalu)] = true
		}
		allBytesFromSource := true
		for _, nalu := range nalsOfSamples(t, smallSamples) {
			if !sourceSet[string(nalu)] {
				allBytesFromSource = false
			}
		}
		c.Check(allBytesFromSource, "every retained NAL keeps its exact source bytes and order")

		// hvcC keeps the VPS and only base layer 0 sets; lhvC holds 2 and 7.
		vse := testVSE(t, small)
		c.Check(vse.LhvC != nil, "lhvC retained for enhancement layers 2 and 7")
		hvcCLayers := configLayerIDs(t, vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_SPS))
		c.Check(len(hvcCLayers) == 1 && hvcCLayers[0] == 0, "hvcC SPS is layer 0 only, got %v", hvcCLayers)
		lhvCLayers := configLayerIDs(t, vse.LhvC.GetNalusForType(hevc.NALU_SPS))
		c.Check(len(lhvCLayers) == 2 && containsByte(lhvCLayers, 2) && containsByte(lhvCLayers, 7),
			"lhvC SPS layers are 2 and 7, got %v", lhvCLayers)
		for _, nalu := range vse.LhvC.GetNalusForType(hevc.NALU_SPS) {
			c.Check(hevc.GetNaluLayerID(nalu[:2]) != 5, "lhvC never keeps the dropped layer 5")
		}
		vpsInConfig := vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)
		c.Check(len(vpsInConfig) == 1 && bytes.Equal(vpsInConfig[0], stream.vps),
			"VPS is kept byte-for-byte and not rewritten")
		// Picture-carried SEI was never promoted to the track config.
		c.Check(len(vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_SEI_PREFIX)) == 0,
			"no picture SEI is hoisted into hvcC")

		// The projected oinf names only the selected OLS and the retained layers.
		oinf := testSgpd(t, small, "oinf").SampleGroupEntries[0].(*mp4.OinfSampleGroupEntry)
		c.Check(len(oinf.OperatingPoints) == 1, "oinf lists one operating point, got %d",
			len(oinf.OperatingPoints))
		op := oinf.OperatingPoints[0]
		c.Check(op.OutputLayerSetIdx == 3, "oinf keeps source OLS index 3, got %d", op.OutputLayerSetIdx)
		var oinfLayers []byte
		var outputCount int
		for _, l := range op.Layers {
			oinfLayers = append(oinfLayers, l.LayerID)
			if l.IsOutputLayer {
				outputCount++
			}
		}
		c.Check(containsByte(oinfLayers, 0) && containsByte(oinfLayers, 2) && containsByte(oinfLayers, 7),
			"oinf layers are 0, 2 and 7, got %v", oinfLayers)
		c.Check(!containsByte(oinfLayers, 5), "oinf never names dropped layer 5")
		c.Check(outputCount == 1, "exactly one display layer is flagged output, got %d", outputCount)
		for _, l := range op.Layers {
			c.Check(int(l.PtlIdx) < len(oinf.ProfileTierLevels),
				"layer %d PTL index %d resolves inside the carried PTL records (%d)",
				l.LayerID, l.PtlIdx, len(oinf.ProfileTierLevels))
		}
		// The carried PTL records keep the source VPS level values. OLS 3 uses
		// source PTL 0 (level 30), 1 (level 31) and 3 (level 33), renumbered to
		// 0, 1, 2 in first-occurrence order but with identical content.
		wantLevels := []byte{30, 31, 33}
		levelMatch := len(oinf.ProfileTierLevels) == len(wantLevels)
		if levelMatch {
			for i, want := range wantLevels {
				if oinf.ProfileTierLevels[i].GeneralLevelIDC != want {
					levelMatch = false
				}
			}
		}
		c.Check(levelMatch, "oinf PTL records carry source level content %v, got %v",
			wantLevels, ptlLevels(oinf))
		// A dependency layer is never marked as an output layer.
		for _, l := range op.Layers {
			if l.LayerID != 7 {
				c.Check(!l.IsOutputLayer, "retained dependency layer %d is not an output layer", l.LayerID)
			}
		}
		var depLayers []byte
		for _, dep := range oinf.DependencyLayers {
			depLayers = append(depLayers, dep.LayerID)
		}
		c.Check(containsByte(depLayers, 0) && containsByte(depLayers, 2) && containsByte(depLayers, 7),
			"oinf dependency table covers retained layers only, got %v", depLayers)

		// linf lists only retained layers with the stream's temporal id 0.
		linf := testSgpd(t, small, "linf").SampleGroupEntries[0].(*mp4.LinfSampleGroupEntry)
		var linfLayers []byte
		for _, l := range linf.Layers {
			linfLayers = append(linfLayers, l.LayerID)
			c.Check(l.MaxTemporalID == 0, "layer %d keeps original temporal id 0, got %d",
				l.LayerID, l.MaxTemporalID)
		}
		c.Check(len(linfLayers) == 3, "linf lists three retained layers, got %v", linfLayers)

		// Timing: fixed 30 fps sample duration and AU count.
		stbl := small.Moov.Trak.Mdia.Minf.Stbl
		c.Check(len(stbl.Stts.SampleTimeDelta) == 1 && stbl.Stts.SampleTimeDelta[0] == 1000,
			"fixed sample duration 1000 preserved")
		c.Check(stbl.Stsz.SampleNumber == uint32(stream.picCount), "stsz rebuilt for %d AUs",
			stream.picCount)

		// OLS 0 is the base-only operating point: every enhancement layer and the
		// lhvC box must disappear, while AU count and the VPS stay.
		baseOut := filepath.Join(t.TempDir(), "ols0.mp4")
		err = run([]string{appName, "add", "-fps", "30", "-ols", "0", annexBPath, baseOut}, &bytes.Buffer{})
		c.Check(err == nil, "mux OLS 0: %v", err)
		base := decodeTestMP4(t, baseOut)
		baseSamples := readTrackSamples(t, base, baseOut)
		logLayerCounts(t, "OLS 0 (base layer only)", baseSamples)
		c.Check(len(baseSamples) == stream.picCount, "OLS 0 keeps every AU, got %d", len(baseSamples))
		baseCounts := naluLayerCounts(t, baseSamples)
		c.Check(len(baseCounts) == 1 && baseCounts[0] > 0, "OLS 0 carries only layer 0, got %v", baseCounts)
		baseVSE := testVSE(t, base)
		c.Check(baseVSE.LhvC == nil, "lhvC removed when no enhancement layer remains")
		c.Check(len(baseVSE.HvcC.DecConfRec.GetNalusForType(hevc.NALU_SPS)) == 1,
			"hvcC keeps the single base-layer SPS")
		baseOinf := testSgpd(t, base, "oinf").SampleGroupEntries[0].(*mp4.OinfSampleGroupEntry)
		c.Check(baseOinf.OperatingPoints[0].OutputLayerSetIdx == 0,
			"base-only oinf keeps source OLS index 0")
		c.Check(len(baseOinf.DependencyLayers) == 1 &&
			baseOinf.DependencyLayers[0].LayerID == 0,
			"base-only oinf dependency table lists layer 0 only")
		baseLinf := testSgpd(t, base, "linf").SampleGroupEntries[0].(*mp4.LinfSampleGroupEntry)
		c.Check(len(baseLinf.Layers) == 1 && baseLinf.Layers[0].LayerID == 0,
			"base-only linf lists layer 0 only")

		// OLS 6 is an additional OLS reusing layer set 1 but displaying only the
		// base view. Its payload is base-only, yet the oinf keeps source index 6.
		reuseOut := filepath.Join(t.TempDir(), "ols6.mp4")
		err = run([]string{appName, "add", "-fps", "30", "-ols", "6", annexBPath, reuseOut}, &bytes.Buffer{})
		c.Check(err == nil, "mux reused-layer-set OLS 6: %v", err)
		reuse := decodeTestMP4(t, reuseOut)
		reuseSamples := readTrackSamples(t, reuse, reuseOut)
		reuseCounts := naluLayerCounts(t, reuseSamples)
		c.Check(len(reuseCounts) == 1 && reuseCounts[0] > 0,
			"OLS 6 carries only the base layer, got %v", reuseCounts)
		reuseOinf := testSgpd(t, reuse, "oinf").SampleGroupEntries[0].(*mp4.OinfSampleGroupEntry)
		c.Check(reuseOinf.OperatingPoints[0].OutputLayerSetIdx == 6,
			"reused-layer-set oinf keeps the source OLS index 6")
		c.Check(testVSE(t, reuse).LhvC == nil, "OLS 6 drops the lhvC box")
	})
}

// TestOperatingPointRoundTrip chains MP4 input selection after a full-layer
// Annex B mux and compares it with a direct Annex B selection, and checks
// timing, errors and the default all-layer mode.
func TestOperatingPointRoundTrip(t *testing.T) {
	stream := generateSyntheticStream(t)
	annexBPath := filepath.Join(t.TempDir(), "synthetic.hevc")
	if err := os.WriteFile(annexBPath, stream.annexB, 0o644); err != nil {
		t.Fatal(err)
	}

	taskcheck.Run(t, func(c *taskcheck.C) {
		// Default mode (no -ols) keeps every layer and the original metadata.
		fullMP4 := filepath.Join(t.TempDir(), "full.mp4")
		var buf bytes.Buffer
		err := run([]string{appName, "add", "-fps", "30", annexBPath, fullMP4}, &buf)
		c.Check(err == nil, "default Annex B mux: %v", err)
		full := decodeTestMP4(t, fullMP4)
		fullSamples := readTrackSamples(t, full, fullMP4)
		logSourceLayerCounts(t, "before selection (generated Annex B)", stream.nalCountPerLayer)
		logLayerCounts(t, "after default all-layer mux", fullSamples)
		fullCounts := naluLayerCounts(t, fullSamples)
		for _, id := range genLayerIDs {
			c.Check(fullCounts[id] > 0, "default mode retains layer %d", id)
			c.Check(fullCounts[id] == stream.nalCountPerLayer[id],
				"layer %d keeps all %d source NAL units in default mode", id, stream.nalCountPerLayer[id])
		}
		c.Check(testVSE(t, full).LhvC != nil, "default mode keeps lhvC")
		fullOinf := testSgpd(t, full, "oinf").SampleGroupEntries[0].(*mp4.OinfSampleGroupEntry)
		c.Check(len(fullOinf.OperatingPoints) == 7, "default oinf lists all seven OLSs, got %d",
			len(fullOinf.OperatingPoints))

		// Re-mux the MP4 selecting OLS 3, and independently select OLS 3 from Annex B.
		mp4Out := filepath.Join(t.TempDir(), "from_mp4.mp4")
		buf.Reset()
		err = run([]string{appName, "add", "-ols", "3", fullMP4, mp4Out}, &buf)
		c.Check(err == nil, "MP4 input OLS 3 selection: %v", err)
		annexBOut := filepath.Join(t.TempDir(), "from_annexb.mp4")
		buf.Reset()
		err = run([]string{appName, "add", "-fps", "30", "-ols", "3", annexBPath, annexBOut}, &buf)
		c.Check(err == nil, "Annex B OLS 3 selection: %v", err)

		fromMP4 := decodeTestMP4(t, mp4Out)
		fromAnnexB := decodeTestMP4(t, annexBOut)
		mp4Samples := readTrackSamples(t, fromMP4, mp4Out)
		annexBSamples := readTrackSamples(t, fromAnnexB, annexBOut)
		c.Check(len(mp4Samples) == len(annexBSamples), "both paths keep the same AU count %d/%d",
			len(mp4Samples), len(annexBSamples))
		samePayload := true
		for i := range mp4Samples {
			if !bytes.Equal(mp4Samples[i], annexBSamples[i]) {
				samePayload = false
			}
		}
		c.Check(samePayload, "MP4 and Annex B selection produce byte-identical retained payloads")

		// Timing is carried over from the source MP4 (timescale, durations, sync).
		srcStbl := full.Moov.Trak.Mdia.Minf.Stbl
		outStbl := fromMP4.Moov.Trak.Mdia.Minf.Stbl
		c.Check(fromMP4.Moov.Trak.Mdia.Mdhd.Timescale == full.Moov.Trak.Mdia.Mdhd.Timescale,
			"timescale carried over")
		c.Check(len(outStbl.Stts.SampleTimeDelta) == len(srcStbl.Stts.SampleTimeDelta),
			"stts entry count preserved")
		var sourceSync, outSync []uint32
		if srcStbl.Stss != nil {
			sourceSync = srcStbl.Stss.SampleNumber
		}
		if outStbl.Stss != nil {
			outSync = outStbl.Stss.SampleNumber
		}
		c.Check(len(sourceSync) > 0 && len(outSync) == len(sourceSync),
			"sync sample positions preserved (%d)", len(sourceSync))
		sizesMatch := true
		for i := range mp4Samples {
			if outStbl.Stsz.GetSampleSize(i+1) != uint32(len(mp4Samples[i])) {
				sizesMatch = false
			}
		}
		c.Check(sizesMatch, "stsz rebuilt to the real filtered sample sizes")
		c.Check(len(outStbl.Stco.ChunkOffset) == 1, "single chunk with real address")
		c.Check(outStbl.Stco.ChunkOffset[0] != 0, "stco chunk offset is fixed up")

		// Composition offsets survive the projection when present on the MP4 source:
		// inject a ctts box with distinct per-AU offsets, re-encode, then select.
		withCtts := filepath.Join(t.TempDir(), "with_ctts.mp4")
		injected := decodeTestMP4(t, fullMP4)
		injectedStbl := injected.Moov.Trak.Mdia.Minf.Stbl
		nrAU := uint32(stream.picCount)
		ctts := &mp4.CttsBox{}
		wantOffsets := make([]int32, nrAU)
		var counts []uint32
		for i := uint32(0); i < nrAU; i++ {
			wantOffsets[i] = int32((i % 2) * 7) // 0,7,0,7...
			counts = append(counts, 1)
		}
		if err := ctts.AddSampleCountsAndOffset(counts, wantOffsets); err != nil {
			t.Fatal(err)
		}
		injectedStbl.AddChild(ctts)
		cfd, err := os.Create(withCtts)
		c.Check(err == nil, "create ctts mp4: %v", err)
		if err == nil {
			err = injected.Encode(cfd)
			cfd.Close()
			c.Check(err == nil, "encode ctts mp4: %v", err)
		}
		// Adding ctts grows moov, so re-point the single chunk at the real mdat
		// payload offset (the library does not fix up stco on encode).
		fixed := decodeTestMP4(t, withCtts)
		var beforeMdat uint64
		for _, box := range fixed.Children {
			if box.Type() != "mdat" {
				beforeMdat += box.Size()
			}
		}
		fixedStbl := fixed.Moov.Trak.Mdia.Minf.Stbl
		fixedStbl.Stco.ChunkOffset[0] = uint32(beforeMdat + fixed.Mdat.HeaderSize())
		ffd, err := os.Create(withCtts)
		c.Check(err == nil, "rewrite fixed ctts mp4: %v", err)
		if err == nil {
			err = fixed.Encode(ffd)
			ffd.Close()
			c.Check(err == nil, "encode fixed ctts mp4: %v", err)
		}
		cttsOut := filepath.Join(t.TempDir(), "ctts_selected.mp4")
		err = run([]string{appName, "add", "-ols", "3", withCtts, cttsOut}, &bytes.Buffer{})
		c.Check(err == nil, "select from ctts source: %v", err)
		if err == nil {
			sel := decodeTestMP4(t, cttsOut)
			selStbl := sel.Moov.Trak.Mdia.Minf.Stbl
			c.Check(selStbl.Ctts != nil, "ctts carried through the projection")
			if selStbl.Ctts != nil {
				offsetMatch := true
				for i := uint32(1); i <= nrAU; i++ {
					if selStbl.Ctts.GetCompositionTimeOffset(i) != wantOffsets[i-1] {
						offsetMatch = false
					}
				}
				c.Check(offsetMatch, "every AU keeps its source composition offset")
			}
		}

		// Spatial markers: a single-view selection drops them; multi-view keeps them.
		spatialMP4 := filepath.Join(t.TempDir(), "spatial_full.mp4")
		err = run([]string{appName, "add", "-spatial", "-fps", "30", annexBPath, spatialMP4},
			&bytes.Buffer{})
		c.Check(err == nil, "spatial full mux: %v", err)
		spatialSingle := filepath.Join(t.TempDir(), "spatial_single.mp4")
		err = run([]string{appName, "add", "-ols", "3", spatialMP4, spatialSingle}, &bytes.Buffer{})
		c.Check(err == nil, "single-view spatial selection: %v", err)
		singleVSE := testVSE(t, decodeTestMP4(t, spatialSingle))
		c.Check(singleVSE.Vexu == nil && singleVSE.Hfov == nil,
			"single-view selection drops vexu/hfov stereo markers")
		spatialMulti := filepath.Join(t.TempDir(), "spatial_multi.mp4")
		err = run([]string{appName, "add", "-ols", "5", spatialMP4, spatialMulti}, &bytes.Buffer{})
		c.Check(err == nil, "multi-view spatial selection: %v", err)
		multiVSE := testVSE(t, decodeTestMP4(t, spatialMulti))
		c.Check(multiVSE.Vexu != nil && multiVSE.Hfov != nil,
			"multi-view selection keeps vexu/hfov markers")

		// Error cases must fail without writing a success-claiming output.
		badOut := filepath.Join(t.TempDir(), "bad.mp4")
		err = run([]string{appName, "add", "-fps", "30", "-ols", "99", annexBPath, badOut},
			&bytes.Buffer{})
		c.Check(err != nil && strings.Contains(err.Error(), "out of range"),
			"invalid OLS number rejected, got %v", err)
		_, statErr := os.Stat(badOut)
		c.Check(os.IsNotExist(statErr), "no output file on invalid OLS")

		err = run([]string{appName, "add", "-ols", "-2", annexBPath, badOut}, &bytes.Buffer{})
		c.Check(err != nil && strings.Contains(err.Error(), "non-negative"),
			"negative -ols rejected, got %v", err)

		// A missing required layer: keep the layer-2 parameter sets but remove its
		// slice NAL units, then ask for OLS 3, whose every AU must contain layer 2.
		var stripped bytes.Buffer
		for _, nalu := range splitAnnexBNalus(stream.annexB) {
			hdr := hevc.ParseNaluHeader(nalu[:2])
			isLayer2Slice := hdr.LayerID == 2 && hevc.IsVideoNaluType(hdr.Type)
			if !isLayer2Slice {
				stripped.Write([]byte{0, 0, 0, 1})
				stripped.Write(nalu)
			}
		}
		strippedPath := filepath.Join(t.TempDir(), "stripped.hevc")
		_ = os.WriteFile(strippedPath, stripped.Bytes(), 0o644)
		err = run([]string{appName, "add", "-fps", "30", "-ols", "3", strippedPath,
			filepath.Join(t.TempDir(), "missing.mp4")}, &bytes.Buffer{})
		c.Check(err != nil && strings.Contains(err.Error(), "missing required nuh_layer_id 2"),
			"access unit missing a required layer is rejected, got %v", err)

		// Missing parameter set: drop the layer-7 SPS but keep its pictures.
		var noSps bytes.Buffer
		for _, nalu := range splitAnnexBNalus(stream.annexB) {
			hdr := hevc.ParseNaluHeader(nalu[:2])
			if hdr.LayerID == 7 && hdr.Type == hevc.NALU_SPS {
				continue
			}
			noSps.Write([]byte{0, 0, 0, 1})
			noSps.Write(nalu)
		}
		noSpsPath := filepath.Join(t.TempDir(), "nosps.hevc")
		_ = os.WriteFile(noSpsPath, noSps.Bytes(), 0o644)
		err = run([]string{appName, "add", "-fps", "30", "-ols", "3", noSpsPath,
			filepath.Join(t.TempDir(), "nosps.mp4")}, &bytes.Buffer{})
		c.Check(err != nil && strings.Contains(err.Error(), "missing SPS for retained nuh_layer_id 7"),
			"missing enhancement SPS is rejected, got %v", err)

		// Fragmented MP4 input is out of scope.
		err = run([]string{appName, "add", "-ols", "0", "../../mp4/testdata/hvc1_init.mp4",
			filepath.Join(t.TempDir(), "frag.mp4")}, &bytes.Buffer{})
		c.Check(err != nil && strings.Contains(err.Error(), "fragmented"),
			"fragmented MP4 rejected, got %v", err)
	})
}
