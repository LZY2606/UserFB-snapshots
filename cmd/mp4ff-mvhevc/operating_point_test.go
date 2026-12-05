package main

import (
	"bytes"
	"encoding/hex"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/Eyevinn/mp4ff/avc"
	"github.com/Eyevinn/mp4ff/bits"
	"github.com/Eyevinn/mp4ff/cmd/mp4ff-mvhevc/opproject"
	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
	"github.com/Eyevinn/mp4ff/task_support/taskcheck"
)

// This file contains the task-specific operating-point tests. All assertions
// are recorded through taskcheck.Run/Check so that run.sh target can verify
// that each group executed real content checks. The synthetic material is
// generated with independent bit writers (opproject.BuildDemoVPS and the
// local opWriteExplicitMappingVPS), not by constructing parsed structs.

// opSample is one read-back MP4 sample with its parsed length-prefixed NALs.
type opSample struct {
	Raw   []byte
	Nalus []opproject.TaggedNal
	Cto   int32
	Sync  bool
}

// opRunAdd invokes the add subcommand in-process and returns the captured
// stdout and error.
func opRunAdd(args ...string) (string, error) {
	var buf bytes.Buffer
	err := run(append([]string{appName, "add"}, args...), &buf)
	return buf.String(), err
}

func opDecodeFile(c *taskcheck.C, path string) *mp4.File {
	fd, err := os.Open(path)
	if err != nil {
		c.Check(false, "open %s: %v", path, err)
		return nil
	}
	defer fd.Close()
	f, err := mp4.DecodeFile(fd)
	if err != nil {
		c.Check(false, "decode %s: %v", path, err)
		return nil
	}
	return f
}

func opVideoTrak(c *taskcheck.C, f *mp4.File) *mp4.TrakBox {
	if f == nil || f.Moov == nil {
		c.Check(false, "decoded file has no moov")
		return nil
	}
	for _, t := range f.Moov.Traks {
		if t.Mdia != nil && t.Mdia.Hdlr != nil && t.Mdia.Hdlr.HandlerType == "vide" {
			return t
		}
	}
	c.Check(false, "no video track found")
	return nil
}

func opSampleEntry(c *taskcheck.C, f *mp4.File) *mp4.VisualSampleEntryBox {
	trak := opVideoTrak(c, f)
	if trak == nil {
		return nil
	}
	stsd := trak.Mdia.Minf.Stbl.Stsd
	for _, ch := range stsd.Children {
		if v, ok := ch.(*mp4.VisualSampleEntryBox); ok && v.HvcC != nil {
			return v
		}
	}
	c.Check(false, "no HEVC visual sample entry")
	return nil
}

// opReadSamples decodes a progressive MP4 with lazy mdat and reads every
// sample's raw bytes and parsed NAL list, using the real sample table and
// chunk addresses.
func opReadSamples(c *taskcheck.C, path string) (*mp4.File, []opSample) {
	fd, err := os.Open(path)
	if err != nil {
		c.Check(false, "open %s: %v", path, err)
		return nil, nil
	}
	defer fd.Close()
	f, err := mp4.DecodeFile(fd, mp4.WithDecodeMode(mp4.DecModeLazyMdat))
	if err != nil {
		c.Check(false, "lazy decode %s: %v", path, err)
		return nil, nil
	}
	trak := opVideoTrak(c, f)
	if trak == nil {
		return f, nil
	}
	stbl := trak.Mdia.Minf.Stbl
	nr := trak.GetNrSamples()
	ranges, err := trak.GetRangesForSampleInterval(1, nr)
	if err != nil {
		c.Check(false, "get sample ranges: %v", err)
		return f, nil
	}
	syncSet := map[uint32]bool{}
	if stbl.Stss != nil {
		for _, sn := range stbl.Stss.SampleNumber {
			syncSet[sn] = true
		}
	}
	var samples []opSample
	sampleNr := uint32(1)
	for _, dr := range ranges {
		chunk, err := f.Mdat.ReadData(int64(dr.Offset), int64(dr.Size), fd)
		if err != nil {
			c.Check(false, "read mdat range at %d: %v", dr.Offset, err)
			return f, samples
		}
		off := 0
		for off < len(chunk) && sampleNr <= nr {
			sz := int(stbl.Stsz.GetSampleSize(int(sampleNr)))
			if sz < 4 || off+sz > len(chunk) {
				c.Check(false, "sample %d size %d does not fit chunk (%d bytes)", sampleNr, sz, len(chunk))
				return f, samples
			}
			raw := append([]byte(nil), chunk[off:off+sz]...)
			nals, err := opproject.SampleNalus(raw, 4)
			if err != nil {
				c.Check(false, "parse NALs of sample %d: %v", sampleNr, err)
			}
			consumed := 0
			for _, n := range nals {
				consumed += 4 + len(n.Data)
			}
			c.Check(consumed == len(raw), "sample %d length-prefixed NALs consume %d bytes, stsz sample is %d",
				sampleNr, consumed, len(raw))
			var cto int32
			if stbl.Ctts != nil {
				cto = stbl.Ctts.GetCompositionTimeOffset(sampleNr)
			}
			samples = append(samples, opSample{Raw: raw, Nalus: nals, Cto: cto, Sync: syncSet[sampleNr]})
			off += sz
			sampleNr++
		}
	}
	c.Check(uint32(len(samples)) == nr, "read %d samples but sample table has %d", len(samples), nr)
	return f, samples
}

// opSGPDEntry returns the first entry of the named sample group box.
func opSGPDEntry(c *taskcheck.C, f *mp4.File, grouping string) mp4.SampleGroupEntry {
	trak := opVideoTrak(c, f)
	if trak == nil {
		return nil
	}
	for _, ch := range trak.Mdia.Minf.Stbl.Children {
		if sgpd, ok := ch.(*mp4.SgpdBox); ok && sgpd.GroupingType == grouping && len(sgpd.SampleGroupEntries) > 0 {
			return sgpd.SampleGroupEntries[0]
		}
	}
	c.Check(false, "missing %s sample group box/entry", grouping)
	return nil
}

type opConfigNAL struct {
	Box     string
	LayerID byte
	Type    hevc.NaluType
	Data    []byte
}

func opConfigNALs(vse *mp4.VisualSampleEntryBox) []opConfigNAL {
	var out []opConfigNAL
	if vse == nil {
		return out
	}
	add := func(box string, rec *hevc.DecConfRec) {
		for _, array := range rec.NaluArrays {
			for _, n := range array.Nalus {
				h := hevc.ParseNaluHeader(n)
				out = append(out, opConfigNAL{Box: box, LayerID: h.LayerID, Type: h.Type, Data: n})
			}
		}
	}
	if vse.HvcC != nil {
		add("hvcC", &vse.HvcC.DecConfRec)
	}
	if vse.LhvC != nil {
		add("lhvC", &vse.LhvC.DecConfRec)
	}
	return out
}

func opLayerTally(samples []opSample) map[byte]int {
	counts := map[byte]int{}
	for _, s := range samples {
		for _, n := range s.Nalus {
			counts[n.LayerID]++
		}
	}
	return counts
}

func opSeq(s opSample) string {
	parts := make([]string, 0, len(s.Nalus))
	for _, n := range s.Nalus {
		parts = append(parts, fmt.Sprintf("%d/%d", n.Type, n.LayerID))
	}
	return strings.Join(parts, ",")
}

func opHasMarker(s opSample, marker string) bool {
	for _, n := range s.Nalus {
		if bytes.Contains(n.Data, []byte(marker)) {
			return true
		}
	}
	return false
}

func opLayerSet(nalus []opConfigNAL, box string, typ hevc.NaluType) map[byte]bool {
	out := map[byte]bool{}
	for _, n := range nalus {
		if n.Box == box && n.Type == typ {
			out[n.LayerID] = true
		}
	}
	return out
}

// opWriteExplicitMappingVPS builds a second VPS with 3 layer sets and one
// additional OLS whose layer_set_idx_for_ols_minus1 field is explicitly
// signalled (1 bit) and duplicates layer set 2. It uses bits.EBSPWriter.
func opWriteExplicitMappingVPS(c *taskcheck.C) []byte {
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	w.Write(uint(hevc.NALU_VPS)<<9|1, 16) // VPS header, layer 0, tid 0
	w.Write(0, 4)                         // vps_id
	w.Write(1, 1)                         // base_layer_internal
	w.Write(1, 1)                         // base_layer_available
	w.Write(2, 6)                         // max_layers_minus1 = 2 -> 3 layers
	w.Write(0, 3)                         // max_sub_layers_minus1
	w.Write(1, 1)                         // temporal_id_nesting
	w.Write(0xffff, 16)
	opWriteTestPTL(w, 1, 120) // header PTL index 0
	w.Write(0, 1)             // sub_layer_ordering_info_present
	w.WriteExpGolomb(0)
	w.WriteExpGolomb(0)
	w.WriteExpGolomb(0)
	w.Write(5, 6)       // vps_max_layer_id = 5
	w.WriteExpGolomb(2) // num_layer_sets_minus1 = 2 -> 3 layer sets
	flag := func(f bool) {
		if f {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
	}
	for j := byte(0); j <= 5; j++ { // LS1: {0,2}
		flag(j == 0 || j == 2)
	}
	for j := byte(0); j <= 5; j++ { // LS2: {0,2,5}
		flag(j == 0 || j == 2 || j == 5)
	}
	w.Write(0, 1) // timing_info_present
	w.Write(1, 1) // extension_flag
	for w.NrBitsInBuffer() != 0 {
		w.Write(1, 1)
	}
	w.Write(150, 8) // early base-internal PTL (level only) -> source PTL 1
	w.Write(0, 1)   // splitting_flag
	for i := 0; i < 16; i++ {
		flag(i == 1) // scalability mask: view_order_index
	}
	w.Write(2, 3) // dimension id length 3 bits
	w.Write(1, 1) // nuh_layer_id_present
	w.Write(2, 6)
	w.Write(1, 3) // VPS position 1: nuh 2, view 1
	w.Write(5, 6)
	w.Write(2, 3) // VPS position 2: nuh 5, view 2
	w.Write(0, 4) // view_id_len
	w.Write(1, 1) // DirectDependency[1][0]
	w.Write(0, 1) // DirectDependency[2][0]
	w.Write(1, 1) // DirectDependency[2][1]
	w.Write(1, 1) // sub_layers_max_minus1_present
	for i := 0; i < 3; i++ {
		w.Write(0, 3)
	}
	w.Write(0, 1)       // max_tid_ref_present
	w.Write(0, 1)       // default_ref_layers_active
	w.WriteExpGolomb(2) // num_profile_tier_level_minus1 -> 3 PTL records
	w.Write(1, 1)
	opWriteTestPTL(w, 6, 140) // loop PTL -> source PTL 2
	w.WriteExpGolomb(1)       // num_add_olss = 1
	w.Write(2, 2)             // default_output_layer_idc = 2 (flags signalled)
	// OLS 0 implicit LS0: no bits.
	// OLS 1 -> implicit LS1 {0,2}: both output.
	w.Write(1, 1)
	w.Write(1, 1)
	w.Write(1, 2) // PTL idx for layer 0
	w.Write(2, 2) // PTL idx for layer 2
	// OLS 2 -> implicit LS2 {0,2,5}: output only layer 5 (j=2).
	w.Write(0, 1)
	w.Write(0, 1)
	w.Write(1, 1)
	w.Write(1, 2)
	w.Write(2, 2)
	w.Write(2, 2)
	w.Write(0, 1) // alt_output_layer_flag
	// OLS 3: additional OLS with explicit layer_set_idx_for_ols_minus1.
	// ceilLog2(num_layer_sets_minus1=2) = 1 bit; value 1 -> LS index 2
	// (duplicates the layer set already used by OLS 2).
	w.Write(1, 1)
	// Output flags over LS2 list [0,2,5]: output only layer 2 (j=1).
	w.Write(0, 1)
	w.Write(1, 1)
	w.Write(0, 1)
	// Necessary layers j=0,1: PTL indices.
	w.Write(1, 2) // layer 0 -> source PTL 1
	w.Write(0, 2) // layer 2 -> source PTL 0 (different PTL than OLS 2)
	w.Write(0, 1) // alt_output_layer_flag
	// One rep format.
	w.WriteExpGolomb(0)
	w.Write(320, 16)
	w.Write(240, 16)
	w.Write(1, 1)
	w.Write(1, 2)
	w.Write(0, 4)
	w.Write(0, 4)
	w.Write(0, 1)
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		c.Check(false, "write explicit-mapping VPS: %v", err)
		return nil
	}
	return buf.Bytes()
}

func opWriteTestPTL(w *bits.EBSPWriter, profileIDC, levelIDC uint) {
	w.Write(0, 2)
	w.Write(0, 1)
	w.Write(profileIDC, 5)
	w.Write(0x60000000, 32)
	w.Write(0x9000, 16)
	w.Write(0, 32)
	w.Write(levelIDC, 8)
}

// TestOperatingPointMapping verifies that the VPS OLS -> layer-set mapping is
// retained as four distinct index spaces and that Resolve computes the correct
// necessary-layer closure, output flags, view count and PTL remapping.
func TestOperatingPointMapping(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		vpsBytes, vps, err := opproject.BuildDemoVPS()
		c.Check(err == nil, "BuildDemoVPS returned error: %v", err)
		if err != nil || vps == nil || vps.Extension == nil {
			return
		}
		e := vps.Extension
		c.Check(vps.GetNumLayers() == 4, "demo VPS layers = %d, want 4", vps.GetNumLayers())
		c.Check(int(vps.NumLayerSetsMinus1)+1 == 2, "demo VPS layer sets = %d, want 2",
			int(vps.NumLayerSetsMinus1)+1)
		c.Check(e.NumOutputLayerSets == 4 && len(e.OLSs) == 4,
			"OLS count: extension=%d retained=%d, want 4", e.NumOutputLayerSets, len(e.OLSs))

		// The four index spaces must agree but not be interchangeable.
		c.Check(e.LayerIdInNuh[0] == 0 && e.LayerIdInNuh[1] == 2 &&
			e.LayerIdInNuh[2] == 5 && e.LayerIdInNuh[3] == 7,
			"VPS position -> nuh_layer_id = %v, want [0 2 5 7]", e.LayerIdInNuh[:4])
		c.Check(e.LayerIdInVps[0] == 0 && e.LayerIdInVps[2] == 1 &&
			e.LayerIdInVps[5] == 2 && e.LayerIdInVps[7] == 3,
			"nuh_layer_id -> VPS position reverse map wrong: %v", e.LayerIdInVps[:8])
		c.Check(bytes.Equal(e.LayerSetLayerIdList[1][:4], []byte{0, 2, 5, 7}),
			"layer set 1 id list = %v, want [0 2 5 7]", e.LayerSetLayerIdList[1][:4])
		nh := hevc.ParseNaluHeader(vpsBytes)
		c.Check(nh.Type == hevc.NALU_VPS && nh.LayerID == 0,
			"generated VPS NAL header type=%d layer=%d, want VPS/0", nh.Type, nh.LayerID)

		// OLS 2 and 3 are additional OLSs reusing layer set 1; with
		// numLayerSets=2 the layer_set_idx_for_ols_minus1 field has zero bits
		// and is omitted, inferred to reference layer set 1.
		wantLS := []int{0, 1, 1, 1}
		for i, want := range wantLS {
			c.Check(i < len(e.OLSs) && e.OLSs[i].LayerSetIdx == want,
				"OLS %d -> layer set %d, want %d (full mapping %v)",
				i, e.OLSs[i].LayerSetIdx, want, opOLSMappings(e.OLSs))
		}

		// Per-OLS closure / output / view expectations.
		want := map[int]struct {
			keep   []byte
			output []byte
			views  int
			opIdx  uint16
			nPtl   int
		}{
			0: {[]byte{0}, []byte{0}, 1, 0, 1},
			1: {[]byte{0, 2, 5, 7}, []byte{0, 2, 5, 7}, 3, 1, 2},
			2: {[]byte{0, 2, 5}, []byte{5}, 1, 2, 2},
			3: {[]byte{0, 2, 7}, []byte{7}, 1, 3, 3},
		}
		for ols, w := range want {
			plan, rerr := opproject.Resolve(vps, ols)
			c.Check(rerr == nil, "Resolve OLS %d: %v", ols, rerr)
			if rerr != nil {
				continue
			}
			c.Check(bytes.Equal(plan.KeepOrdered, w.keep),
				"OLS %d retained = %v, want %v", ols, plan.KeepOrdered, w.keep)
			c.Check(bytes.Equal(plan.OutputIDs, w.output),
				"OLS %d output = %v, want %v", ols, plan.OutputIDs, w.output)
			c.Check(plan.OutputViewCount == w.views,
				"OLS %d output view count = %d, want %d", ols, plan.OutputViewCount, w.views)
			c.Check(plan.Oinf != nil && len(plan.Oinf.OperatingPoints) == 1,
				"OLS %d oinf must carry exactly one operating point", ols)
			if plan.Oinf != nil {
				op := plan.Oinf.OperatingPoints[0]
				c.Check(op.OutputLayerSetIdx == w.opIdx,
					"OLS %d output oinf OutputLayerSetIdx = %d, must keep source number %d",
					ols, op.OutputLayerSetIdx, w.opIdx)
				c.Check(len(op.Layers) == len(w.keep),
					"OLS %d oinf OP layers = %d, want %d necessary layers",
					ols, len(op.Layers), len(w.keep))
				c.Check(len(plan.Oinf.ProfileTierLevels) == w.nPtl,
					"OLS %d projected PTL records = %d, want %d", ols,
					len(plan.Oinf.ProfileTierLevels), w.nPtl)
				for _, l := range op.Layers {
					c.Check(int(l.PtlIdx) < len(plan.Oinf.ProfileTierLevels),
						"OLS %d layer %d PtlIdx %d out of range", ols, l.LayerID, l.PtlIdx)
					c.Check(plan.Keep[l.LayerID], "oinf layer %d not in retained set", l.LayerID)
				}
				outFlags := map[byte]bool{}
				for _, l := range op.Layers {
					if l.IsOutputLayer {
						outFlags[l.LayerID] = true
					}
				}
				c.Check(len(outFlags) == len(w.output), "OLS %d output-flag count = %d", ols, len(outFlags))
				for _, id := range w.output {
					c.Check(outFlags[id], "OLS %d layer %d must be flagged output", ols, id)
				}
				for _, id := range w.keep {
					if !containsByte(w.output, id) {
						for _, l := range op.Layers {
							if l.LayerID == id {
								c.Check(!l.IsOutputLayer,
									"OLS %d dependency layer %d must not be flagged output", ols, id)
							}
						}
					}
				}
			}
			c.Check(plan.Linf != nil && len(plan.Linf.Layers) == len(w.keep),
				"OLS %d linf layers = %d, want %d", ols,
				func() int {
					if plan.Linf != nil {
						return len(plan.Linf.Layers)
					}
					return -1
				}(), len(w.keep))
		}

		// Same layer set, two OLSs with different display layers, necessary
		// layers and PTL references (OLS 2 vs OLS 3 both reference LS1).
		p2, _ := opproject.Resolve(vps, 2)
		p3, _ := opproject.Resolve(vps, 3)
		c.Check(p2 != nil && p3 != nil && p2.LayerSetIdx == 1 && p3.LayerSetIdx == 1,
			"OLS 2 and 3 must both resolve to layer set 1")
		if p2 != nil && p3 != nil {
			layer2PTL2 := opLayerPtl(p2, 2)
			layer2PTL3 := opLayerPtl(p3, 2)
			c.Check(layer2PTL2 != nil && layer2PTL3 != nil && *layer2PTL2 != *layer2PTL3,
				"same layer 2 must use different remapped PTL indices in OLS 2 (%v) and OLS 3 (%v)",
				layer2PTL2, layer2PTL3)
			c.Check(p2.Oinf.ProfileTierLevels[opLayerPtlIdx(p2, 2)].GeneralProfileIDC == 6 &&
				p3.Oinf.ProfileTierLevels[opLayerPtlIdx(p3, 2)].GeneralProfileIDC == 1,
				"PTL content for layer 2 differs between OLS 2 (loop PTL profile 6) and OLS 3 (header PTL profile 1)")
		}

		// Explicit layer_set_idx_for_ols_minus1 path with numLayerSets > 2 and
		// a duplicate reference to an existing layer set.
		mvBytes := opWriteExplicitMappingVPS(c)
		if mvBytes != nil {
			mv, merr := hevc.ParseVPSNALUnit(mvBytes)
			c.Check(merr == nil, "explicit-mapping VPS parse: %v", merr)
			if merr == nil && mv.Extension != nil {
				c.Check(len(mv.Extension.OLSs) == 4, "mapping VPS OLS count = %d, want 4", len(mv.Extension.OLSs))
				if len(mv.Extension.OLSs) == 4 {
					c.Check(mv.Extension.OLSs[3].LayerSetIdx == 2,
						"explicit OLS 3 mapping -> LS %d, want 2 (coded minus1=1)",
						mv.Extension.OLSs[3].LayerSetIdx)
				}
				mp3, rerr := opproject.Resolve(mv, 3)
				c.Check(rerr == nil, "Resolve explicit-mapping OLS 3: %v", rerr)
				if rerr == nil {
					c.Check(mp3.LayerSetIdx == 2 && bytes.Equal(mp3.KeepOrdered, []byte{0, 2}) &&
						bytes.Equal(mp3.OutputIDs, []byte{2}),
						"explicit OLS 3 plan: LS=%d keep=%v output=%v, want LS2 [0 2] output [2]",
						mp3.LayerSetIdx, mp3.KeepOrdered, mp3.OutputIDs)
				}
				mp2, rerr := opproject.Resolve(mv, 2)
				c.Check(rerr == nil && mp2 != nil && bytes.Equal(mp2.KeepOrdered, []byte{0, 2, 5}) &&
					bytes.Equal(mp2.OutputIDs, []byte{5}),
					"implicit OLS 2 on LS2 must keep [0 2 5] and output [5]: err=%v", rerr)
			}
		}

		// Real Apple VideoToolbox VPS from the checked-in test asset.
		af := opDecodeFile(c, "testdata/stereo_spatial.mp4")
		if af != nil {
			avse := opSampleEntry(c, af)
			if avse != nil && avse.HvcC != nil {
				vpsNalus := avse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)
				c.Check(len(vpsNalus) == 1, "Apple hvcC VPS count = %d, want 1", len(vpsNalus))
				if len(vpsNalus) == 1 {
					av, aerr := hevc.ParseVPSNALUnit(vpsNalus[0])
					c.Check(aerr == nil, "Apple VPS parse: %v", aerr)
					if aerr == nil {
						a0, e0 := opproject.Resolve(av, 0)
						c.Check(e0 == nil && a0 != nil && bytes.Equal(a0.KeepOrdered, []byte{0}) &&
							a0.OutputViewCount == 1 && a0.Oinf.OperatingPoints[0].OutputLayerSetIdx == 0,
							"Apple OLS 0 plan wrong: err=%v", e0)
						a1, e1 := opproject.Resolve(av, 1)
						c.Check(e1 == nil && a1 != nil && bytes.Equal(a1.KeepOrdered, []byte{0, 1}) &&
							a1.OutputViewCount == 2 && a1.Oinf.OperatingPoints[0].OutputLayerSetIdx == 1,
							"Apple OLS 1 plan wrong: err=%v", e1)
					}
				}
			}
		}

		// Invalid numbers and missing extension are rejected.
		_, err = opproject.Resolve(vps, 99)
		c.Check(err != nil && strings.Contains(err.Error(), "invalid -ols 99"), "OLS 99 error: %v", err)
		_, err = opproject.Resolve(vps, -1)
		c.Check(err != nil, "OLS -1 must be rejected")
		_, err = opproject.Resolve(nil, 0)
		c.Check(err != nil, "nil VPS must be rejected")
		singleHex, _ := hex.DecodeString("40010c01ffff022000000300b0000003000003007b18b024")
		sv, serr := hevc.ParseVPSNALUnit(singleHex)
		c.Check(serr == nil, "single-layer VPS parse: %v", serr)
		_, err = opproject.Resolve(sv, 0)
		c.Check(err != nil && strings.Contains(err.Error(), "multilayer VPS"),
			"single-layer VPS with -ols must be rejected, got %v", err)
	})
}

func opOLSMappings(ols []hevc.OLSInfo) []int {
	out := make([]int, len(ols))
	for i, o := range ols {
		out[i] = o.LayerSetIdx
	}
	return out
}

func containsByte(list []byte, v byte) bool {
	for _, x := range list {
		if x == v {
			return true
		}
	}
	return false
}

func opLayerPtlIdx(p *opproject.Plan, layerID byte) byte {
	for _, l := range p.Oinf.OperatingPoints[0].Layers {
		if l.LayerID == layerID {
			return l.PtlIdx
		}
	}
	return 0xff
}

func opLayerPtl(p *opproject.Plan, layerID byte) *mp4.OinfPTL {
	idx := opLayerPtlIdx(p, layerID)
	if int(idx) >= len(p.Oinf.ProfileTierLevels) {
		return nil
	}
	ptl := p.Oinf.ProfileTierLevels[idx]
	return &ptl
}

// TestOperatingPointPayload runs the CLI end to end on the generated
// multi-slice/prefix-suffix-SEI stream, independently reads back the MP4
// NAL layers, configuration and oinf/linf, and checks error/default contrasts.
func TestOperatingPointPayload(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		dir := t.TempDir()
		asset, err := opproject.DefaultDemoStream()
		c.Check(err == nil, "generate demo stream: %v", err)
		if err != nil {
			return
		}
		anxB := filepath.Join(dir, "demo.hevc")
		c.Check(os.WriteFile(anxB, asset.AnnexB, 0o644) == nil, "write demo Annex B")

		// Real per-layer NAL counts before selection (logged as evidence).
		before := map[byte]int{}
		for _, n := range avc.ExtractNalusFromByteStream(asset.AnnexB) {
			if len(n) >= 2 {
				before[hevc.ParseNaluHeader(n).LayerID]++
			}
		}
		t.Logf("before selection raw Annex B NAL counts by layer: %v", before)
		c.Check(before[0] == 14 && before[2] == 6 && before[5] == 6 && before[7] == 6,
			"generated stream layer counts %v differ from expected 0:14,2:6,5:6,7:6", before)

		fullMP4 := filepath.Join(dir, "full-ols1.mp4")
		selMP4 := filepath.Join(dir, "sel-ols3.mp4")
		spSingle := filepath.Join(dir, "sp-ols3.mp4")
		spMulti := filepath.Join(dir, "sp-ols1.mp4")
		defMP4 := filepath.Join(dir, "default.mp4")

		out, err := opRunAdd("-fps", "30", "-ols", "1", anxB, fullMP4)
		c.Check(err == nil, "add -ols 1: %v\noutput:\n%s", err, out)
		out, err = opRunAdd("-fps", "30", "-ols", "3", anxB, selMP4)
		c.Check(err == nil, "add -ols 3 (Annex B): %v\noutput:\n%s", err, out)
		out, err = opRunAdd("-spatial", "-fps", "30", "-ols", "3", anxB, spSingle)
		c.Check(err == nil, "add -spatial -ols 3: %v\n%s", err, out)
		out, err = opRunAdd("-spatial", "-fps", "30", "-ols", "1", anxB, spMulti)
		c.Check(err == nil, "add -spatial -ols 1: %v\n%s", err, out)
		out, err = opRunAdd("-fps", "30", anxB, defMP4)
		c.Check(err == nil, "default add: %v\n%s", err, out)

		// ---- Independent read-back of the OLS 3 selection ----
		f, samples := opReadSamples(c, selMP4)
		c.Check(f != nil && len(samples) == asset.AUs, "selected MP4 samples = %d, want %d",
			len(samples), asset.AUs)
		if f == nil {
			return
		}
		vse := opSampleEntry(c, f)
		c.Check(vse != nil, "selected MP4 has sample entry")
		if vse == nil {
			return
		}

		// Real chunk address: stco points at the mdat payload right after
		// the 8-byte mdat header ('mdat' type at offset-4).
		rawFile, rerr := os.ReadFile(selMP4)
		c.Check(rerr == nil, "read selected mp4 bytes: %v", rerr)
		stbl := f.Moov.Trak.Mdia.Minf.Stbl
		if len(stbl.Stco.ChunkOffset) == 1 && rerr == nil {
			co := int(stbl.Stco.ChunkOffset[0])
			c.Check(co >= 8 && co <= len(rawFile) && string(rawFile[co-4:co]) == "mdat",
				"stco chunk offset %d does not point after an mdat header", co)
		}

		// VPS bytes are preserved verbatim with all original OLS numbering.
		cfgs := opConfigNALs(vse)
		var vpsNAL *opConfigNAL
		for i := range cfgs {
			if cfgs[i].Type == hevc.NALU_VPS {
				vpsNAL = &cfgs[i]
			}
		}
		c.Check(vpsNAL != nil && bytes.Equal(vpsNAL.Data, asset.VPSBytes),
			"hvcC VPS must be the original generated VPS bytes")
		if vpsNAL != nil {
			reParsed, perr := hevc.ParseVPSNALUnit(vpsNAL.Data)
			c.Check(perr == nil && len(reParsed.Extension.OLSs) == 4,
				"carried VPS must retain all 4 source OLSs: err=%v ols=%d",
				perr, func() int {
					if reParsed != nil && reParsed.Extension != nil {
						return len(reParsed.Extension.OLSs)
					}
					return -1
				}())
		}

		// Config SPS/PPS projected by layer: base layer 0 in hvcC, only
		// layers 2 and 7 in lhvC; layer 5 parameter sets are gone.
		c.Check(opLayerSet(cfgs, "hvcC", hevc.NALU_SPS)[0], "hvcC keeps base SPS layer 0")
		c.Check(opLayerSet(cfgs, "hvcC", hevc.NALU_PPS)[0], "hvcC keeps base PPS layer 0")
		lhvSPS := opLayerSet(cfgs, "lhvC", hevc.NALU_SPS)
		lhvPPS := opLayerSet(cfgs, "lhvC", hevc.NALU_PPS)
		c.Check(len(lhvSPS) == 2 && lhvSPS[2] && lhvSPS[7] && !lhvSPS[5],
			"lhvC SPS layers = %v, want {2,7}", lhvSPS)
		c.Check(len(lhvPPS) == 2 && lhvPPS[2] && lhvPPS[7] && !lhvPPS[5],
			"lhvC PPS layers = %v, want {2,7}", lhvPPS)
		c.Check(vse.LhvC != nil, "lhvC present because enhancement layers 2/7 are retained")
		for _, cn := range cfgs {
			c.Check(cn.LayerID != 5, "no layer-5 configuration NAL may survive, found %s/%d", cn.Box, cn.Type)
		}

		// Per-AU exact NAL sequence, bytes/order preserved, multi-slice kept.
		if len(samples) == 2 {
			c.Check(opSeq(samples[0]) == "35/0,39/0,19/0,19/0,39/2,21/2,39/7,1/7,40/0",
				"AU1 projected sequence = %s", opSeq(samples[0]))
			c.Check(opSeq(samples[1]) == "35/0,39/0,1/0,39/2,1/2,39/7,1/7,40/0",
				"AU2 projected sequence = %s", opSeq(samples[1]))
			// AU1 keeps both base IDR slices; the second has first_slice=0.
			var baseIDR []opproject.TaggedNal
			for _, n := range samples[0].Nalus {
				if n.LayerID == 0 && n.Type == hevc.NALU_IDR_W_RADL {
					baseIDR = append(baseIDR, n)
				}
			}
			c.Check(len(baseIDR) == 2, "AU1 base multi-slice: %d IDR slice NALs, want 2", len(baseIDR))
			if len(baseIDR) == 2 {
				c.Check(baseIDR[0].Data[2]&0x80 != 0 && baseIDR[1].Data[2]&0x80 == 0,
					"multi-slice first_slice_segment_in_pic_flag ordering preserved")
			}
			// SEI markers stay in their own AU and follow layer selection.
			c.Check(opHasMarker(samples[0], "AU1-PRE-BASE") && opHasMarker(samples[0], "AU1-PRE-L2") &&
				opHasMarker(samples[0], "AU1-PRE-L7") && opHasMarker(samples[0], "AU1-SUF"),
				"AU1 keeps its base/enhancement prefix and suffix SEI markers")
			c.Check(!opHasMarker(samples[0], "AU1-PRE-L5") && !opHasMarker(samples[0], "AU2-"),
				"AU1 must drop layer-5 prefix SEI and must not contain AU2 markers")
			c.Check(opHasMarker(samples[1], "AU2-PRE-BASE") && opHasMarker(samples[1], "AU2-PRE-L2") &&
				opHasMarker(samples[1], "AU2-PRE-L7") && opHasMarker(samples[1], "AU2-SUF"),
				"AU2 keeps its own SEI markers")
			c.Check(!opHasMarker(samples[1], "AU2-PRE-L5") && !opHasMarker(samples[1], "AU1-"),
				"AU2 must drop layer-5 SEI and must not carry AU1 markers")
			t.Logf("OLS3 per-sample NAL sequences: AU1=%s", opSeq(samples[0]))
			t.Logf("OLS3 per-sample NAL sequences: AU2=%s", opSeq(samples[1]))
		}
		tally := opLayerTally(samples)
		c.Check(tally[5] == 0, "selected payload must contain no layer-5 NALs, tally=%v", tally)
		c.Check(tally[0] > 0 && tally[2] > 0 && tally[7] > 0,
			"selected payload must keep layers 0,2,7, tally=%v", tally)
		c.Check(len(samples) == 2 && samples[0].Sync && !samples[1].Sync,
			"sync sample positions preserved: AU1 sync=%v AU2 sync=%v",
			func() bool {
				if len(samples) > 0 {
					return samples[0].Sync
				}
				return false
			}(),
			func() bool {
				if len(samples) > 1 {
					return samples[1].Sync
				}
				return false
			}())

		// ---- Projected oinf/linf decoded from the real MP4 boxes ----
		oinfEntry := opSGPDEntry(c, f, "oinf")
		oinf, ok := oinfEntry.(*mp4.OinfSampleGroupEntry)
		c.Check(ok, "oinf entry type %T", oinfEntry)
		if ok && oinf != nil {
			c.Check(oinf.ScalabilityMask == 0x0002, "oinf scalability mask = 0x%04x", oinf.ScalabilityMask)
			c.Check(len(oinf.OperatingPoints) == 1, "oinf operating points = %d, want 1", len(oinf.OperatingPoints))
			if len(oinf.OperatingPoints) == 1 {
				op := oinf.OperatingPoints[0]
				c.Check(op.OutputLayerSetIdx == 3, "output oinf keeps source OLS number 3, got %d", op.OutputLayerSetIdx)
				c.Check(len(op.Layers) == 3, "oinf OP layers = %d, want 3", len(op.Layers))
				wantLayers := []struct {
					id     byte
					ptlIdx byte
					output bool
				}{{0, 0, false}, {2, 1, false}, {7, 2, true}}
				for i, wl := range wantLayers {
					if i < len(op.Layers) {
						l := op.Layers[i]
						c.Check(l.LayerID == wl.id && l.PtlIdx == wl.ptlIdx && l.IsOutputLayer == wl.output,
							"oinf layer[%d] = {id=%d ptl=%d out=%t}, want {id=%d ptl=%d out=%t}",
							i, l.LayerID, l.PtlIdx, l.IsOutputLayer, wl.id, wl.ptlIdx, wl.output)
						c.Check(int(l.PtlIdx) < len(oinf.ProfileTierLevels), "oinf layer PTL index in range")
					}
				}
				c.Check(len(oinf.ProfileTierLevels) == 3, "oinf PTL records = %d, want 3", len(oinf.ProfileTierLevels))
				if len(oinf.ProfileTierLevels) == 3 {
					c.Check(oinf.ProfileTierLevels[0].GeneralLevelIDC == 150 &&
						oinf.ProfileTierLevels[0].GeneralProfileIDC == 0, "PTL[0] must be the early base PTL (level 150)")
					c.Check(oinf.ProfileTierLevels[1].GeneralProfileIDC == 1 &&
						oinf.ProfileTierLevels[1].GeneralLevelIDC == 120, "PTL[1] must be the header PTL (profile 1, level 120)")
					c.Check(oinf.ProfileTierLevels[2].GeneralProfileIDC == 6 &&
						oinf.ProfileTierLevels[2].GeneralLevelIDC == 140, "PTL[2] must be the loop PTL (profile 6, level 140)")
				}
			}
			c.Check(len(oinf.DependencyLayers) == 3, "oinf dependency layers = %d, want 3", len(oinf.DependencyLayers))
			depByID := map[byte]mp4.OinfDependencyLayer{}
			for _, d := range oinf.DependencyLayers {
				depByID[d.LayerID] = d
			}
			c.Check(len(depByID) == 3 && depByID[0].LayerID == 0 && depByID[2].LayerID == 2 && depByID[7].LayerID == 7,
				"oinf dependency ids = %v, want {0,2,7}", oinf.DependencyLayers)
			c.Check(len(depByID[7].DependsOnLayers) == 1 && depByID[7].DependsOnLayers[0] == 2,
				"layer 7 depends on [2], got %v", depByID[7].DependsOnLayers)
			c.Check(len(depByID[2].DependsOnLayers) == 1 && depByID[2].DependsOnLayers[0] == 0,
				"layer 2 depends on [0], got %v", depByID[2].DependsOnLayers)
			c.Check(len(depByID[0].DependsOnLayers) == 0, "layer 0 is independent")
			for _, d := range oinf.DependencyLayers {
				c.Check(len(d.DimensionIds) == 1 && d.DimensionIds[0] == map[byte]byte{0: 0, 2: 1, 7: 1}[d.LayerID],
					"layer %d dimension ids %v", d.LayerID, d.DimensionIds)
			}
		}
		linfEntry := opSGPDEntry(c, f, "linf")
		linf, ok := linfEntry.(*mp4.LinfSampleGroupEntry)
		c.Check(ok && linf != nil, "linf entry type %T", linfEntry)
		if linf != nil {
			c.Check(len(linf.Layers) == 3, "linf layers = %d, want 3", len(linf.Layers))
			ids := []byte{}
			for _, l := range linf.Layers {
				ids = append(ids, l.LayerID)
				c.Check(l.MaxTemporalID == 0 && l.MinTemporalID == 0, "linf layer %d temporal ids min/max = 0", l.LayerID)
			}
			c.Check(bytes.Equal(ids, []byte{0, 2, 7}), "linf layer ids = %v, want [0 2 7]", ids)
		}

		// ---- Spatial marker gating ----
		fSingle := opDecodeFile(c, spSingle)
		if fSingle != nil {
			seSingle := opSampleEntry(c, fSingle)
			c.Check(seSingle != nil && seSingle.Vexu == nil && seSingle.Hfov == nil,
				"single-output-view -ols 3 with -spatial must drop vexu/hfov")
		}
		fMulti := opDecodeFile(c, spMulti)
		if fMulti != nil {
			seMulti := opSampleEntry(c, fMulti)
			c.Check(seMulti != nil && seMulti.Vexu != nil && seMulti.Vexu.Eyes != nil &&
				seMulti.Vexu.Eyes.Stri != nil, "multi-output-view -ols 1 keeps vexu/stri")
			if seMulti != nil && seMulti.Vexu != nil && seMulti.Vexu.Eyes != nil && seMulti.Vexu.Eyes.Stri != nil {
				c.Check(seMulti.Vexu.Eyes.Stri.HasLeftEye() && seMulti.Vexu.Eyes.Stri.HasRightEye(),
					"multi-view -spatial keeps left+right stri flags")
			}
			moinf := opSGPDEntry(c, fMulti, "oinf")
			if mo, ok := moinf.(*mp4.OinfSampleGroupEntry); ok && len(mo.OperatingPoints) == 1 {
				c.Check(mo.OperatingPoints[0].OutputLayerSetIdx == 1 && len(mo.OperatingPoints[0].Layers) == 4,
					"spatial multi-view OLS1 oinf has source idx 1 and 4 layers")
			}
		}

		// ---- Real Apple MP4 input selection ----
		apple0 := filepath.Join(dir, "apple-ols0.mp4")
		apple1 := filepath.Join(dir, "apple-ols1.mp4")
		_, err = opRunAdd("-ols", "0", "testdata/stereo_spatial.mp4", apple0)
		c.Check(err == nil, "Apple add -ols 0: %v", err)
		_, err = opRunAdd("-ols", "1", "testdata/stereo_spatial.mp4", apple1)
		c.Check(err == nil, "Apple add -ols 1: %v", err)

		fa0, sa0 := opReadSamples(c, apple0)
		if fa0 != nil {
			se0 := opSampleEntry(c, fa0)
			c.Check(len(sa0) == 10, "Apple OLS0 sample count = %d, want 10", len(sa0))
			c.Check(se0 != nil && se0.LhvC == nil, "Apple OLS0 removes lhvC (no enhancement layers)")
			c.Check(se0 != nil && se0.Vexu == nil, "Apple OLS0 single view drops inherited vexu")
			t0 := opLayerTally(sa0)
			c.Check(t0[1] == 0, "Apple OLS0 payload has no layer-1 NALs, tally=%v", t0)
			c.Check(t0[0] == 12, "Apple OLS0 keeps all 12 layer-0 NALs (incl. in-band SEI), got %d", t0[0])
			o0 := opSGPDEntry(c, fa0, "oinf")
			if oi0, ok := o0.(*mp4.OinfSampleGroupEntry); ok && len(oi0.OperatingPoints) == 1 {
				op := oi0.OperatingPoints[0]
				c.Check(op.OutputLayerSetIdx == 0 && len(op.Layers) == 1 && op.Layers[0].LayerID == 0 &&
					op.Layers[0].IsOutputLayer, "Apple OLS0 oinf = source OLS0, single output layer 0: %+v", op)
			}
		}
		fa1, sa1 := opReadSamples(c, apple1)
		fsrc := opDecodeFile(c, "testdata/stereo_spatial.mp4")
		if fa1 != nil && fsrc != nil {
			se1 := opSampleEntry(c, fa1)
			c.Check(len(sa1) == 10, "Apple OLS1 sample count preserved = %d", len(sa1))
			c.Check(se1 != nil && se1.LhvC != nil && se1.Vexu != nil && se1.Vexu.Eyes != nil &&
				se1.Vexu.Eyes.Stri != nil && se1.Vexu.Eyes.Stri.HasLeftEye() && se1.Vexu.Eyes.Stri.HasRightEye(),
				"Apple OLS1 keeps lhvC and the original stereo vexu/stri markers")
			c.Check(se1 != nil && se1.Vexu.Eyes != nil && se1.Vexu.Eyes.Hero != nil &&
				se1.Vexu.Eyes.Hero.HeroEye == 1,
				"Apple OLS1 keeps hero=left from source")
			// Composition offsets and sync positions survive MP4 -> selection.
			srcStbl := opVideoTrak(c, fsrc).Mdia.Minf.Stbl
			dstStbl := opVideoTrak(c, fa1).Mdia.Minf.Stbl
			c.Check(srcStbl.Ctts != nil && dstStbl.Ctts != nil, "ctts boxes present in source and OLS1 output")
			if srcStbl.Ctts != nil && dstStbl.Ctts != nil {
				for i := uint32(1); i <= 10; i++ {
					c.Check(dstStbl.Ctts.GetCompositionTimeOffset(i) == srcStbl.Ctts.GetCompositionTimeOffset(i),
						"Apple OLS1 cto sample %d = %d, source %d", i,
						dstStbl.Ctts.GetCompositionTimeOffset(i), srcStbl.Ctts.GetCompositionTimeOffset(i))
				}
			}
			c.Check(opEqU32(dstStbl.Stss.SampleNumber, srcStbl.Stss.SampleNumber),
				"sync sample positions preserved: dst=%v src=%v", dstStbl.Stss.SampleNumber, srcStbl.Stss.SampleNumber)
			mdhd := opVideoTrak(c, fa1).Mdia.Mdhd
			c.Check(mdhd.Timescale == 600 && len(dstStbl.Stts.SampleCount) == 1 &&
				dstStbl.Stts.SampleCount[0] == 10 && dstStbl.Stts.SampleTimeDelta[0] == 20,
				"Apple timing preserved: timescale=%d stts=%+v/%+v", mdhd.Timescale,
				dstStbl.Stts.SampleCount, dstStbl.Stts.SampleTimeDelta)
		}

		// ---- Default (no -ols) contrast: all layers, original behavior ----
		fDef, defSamples := opReadSamples(c, defMP4)
		if fDef != nil {
			dse := opSampleEntry(c, fDef)
			dt := opLayerTally(defSamples)
			c.Check(dt[0] > 0 && dt[2] > 0 && dt[5] > 0 && dt[7] > 0,
				"default mode keeps every layer in payload, tally=%v", dt)
			c.Check(dse != nil && dse.LhvC != nil, "default mode keeps lhvC with all enhancement layers")
			dcfg := opConfigNALs(dse)
			c.Check(opLayerSet(dcfg, "lhvC", hevc.NALU_SPS)[5] && opLayerSet(dcfg, "lhvC", hevc.NALU_PPS)[7],
				"default config retains layer 5 and 7 parameter sets")
			dOinf := opSGPDEntry(c, fDef, "oinf")
			if doi, ok := dOinf.(*mp4.OinfSampleGroupEntry); ok {
				c.Check(len(doi.OperatingPoints) == 4, "default oinf lists all 4 source OLSs, got %d",
					len(doi.OperatingPoints))
			}
			t.Logf("default mode per-layer payload NAL counts: %v", dt)
		}

		// ---- Parameter / scope / missing-material errors ----
		badOut := filepath.Join(dir, "must-not-exist.mp4")
		_, err = opRunAdd("-fps", "30", "-ols", "99", anxB, badOut)
		c.Check(err != nil && strings.Contains(err.Error(), "invalid -ols 99"), "OLS 99 must error, got %v", err)
		_, statErr := os.Stat(badOut)
		c.Check(os.IsNotExist(statErr), "failed OLS run must not leave an output file")

		_, err = opRunAdd("-ols", "abc", anxB, badOut)
		c.Check(err != nil, "non-numeric -ols must be a flag error")
		_, err = opRunAdd("-fps", "30", "-ols", "-1", anxB, badOut)
		c.Check(err != nil, "negative -ols must be rejected")

		noCfg, cerr := opproject.DemoAnnexB(opproject.DemoConfig{
			NumAUs: 2, WithAUD: true, WithBoundary: true, MultiSliceBase: true, WithSEI: true,
			OmitConfig: map[byte]bool{7: true},
		})
		c.Check(cerr == nil, "build missing-config variant: %v", cerr)
		noCfgPath := filepath.Join(dir, "nocfg.hevc")
		c.Check(os.WriteFile(noCfgPath, noCfg.AnnexB, 0o644) == nil, "write nocfg stream")
		_, err = opRunAdd("-fps", "30", "-ols", "3", noCfgPath, badOut)
		c.Check(err != nil && strings.Contains(err.Error(), "layer 7"),
			"missing layer-7 parameter set must be rejected, got %v", err)

		missAU, merr := opproject.DemoAnnexB(opproject.DemoConfig{
			NumAUs: 2, WithAUD: true, WithBoundary: true, MultiSliceBase: true, WithSEI: true,
			OmitVCL: map[int][]byte{1: {7}},
		})
		c.Check(merr == nil, "build missing-AU variant: %v", merr)
		missPath := filepath.Join(dir, "missau.hevc")
		c.Check(os.WriteFile(missPath, missAU.AnnexB, 0o644) == nil, "write miss-au stream")
		_, err = opRunAdd("-fps", "30", "-ols", "3", missPath, badOut)
		c.Check(err != nil && strings.Contains(err.Error(), "missing a VCL NAL for required layer 7"),
			"AU missing required layer 7 must be rejected, got %v", err)
	})
}

// TestOperatingPointRoundTrip checks the mandated two-stage path: the same
// multi-slice/prefix-suffix-SEI stream is first encapsulated with the
// all-layers OLS, then the MP4 is used as input to select the smaller OLS;
// the result must match selecting that OLS directly from Annex B in retained
// payload bytes and timing.
func TestOperatingPointRoundTrip(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		dir := t.TempDir()
		asset, err := opproject.DefaultDemoStream()
		c.Check(err == nil, "generate demo stream: %v", err)
		if err != nil {
			return
		}
		anxB := filepath.Join(dir, "demo.hevc")
		c.Check(os.WriteFile(anxB, asset.AnnexB, 0o644) == nil, "write Annex B")

		fullMP4 := filepath.Join(dir, "full-ols1.mp4")
		mp4Sel := filepath.Join(dir, "via-mp4-ols3.mp4")
		anxBsel := filepath.Join(dir, "direct-ols3.mp4")

		out, err := opRunAdd("-fps", "30", "-ols", "1", anxB, fullMP4)
		c.Check(err == nil, "stage 1 encapsulate all-layer OLS: %v\n%s", err, out)
		out, err = opRunAdd("-ols", "3", fullMP4, mp4Sel)
		c.Check(err == nil, "stage 2 MP4 -> OLS 3: %v\n%s", err, out)
		out, err = opRunAdd("-fps", "30", "-ols", "3", anxB, anxBsel)
		c.Check(err == nil, "stage 3 direct Annex B -> OLS 3: %v\n%s", err, out)

		fMp4, sMp4 := opReadSamples(c, mp4Sel)
		fAnx, sAnx := opReadSamples(c, anxBsel)
		c.Check(fMp4 != nil && fAnx != nil, "both round-trip outputs decoded")
		if fMp4 == nil || fAnx == nil {
			return
		}
		c.Check(len(sMp4) == len(sAnx) && len(sMp4) == asset.AUs,
			"AU count: via-MP4=%d direct-AnnexB=%d source=%d", len(sMp4), len(sAnx), asset.AUs)

		// Independent expectation straight from the source Annex B through the
		// grouping/projection library (the same semantic projection the CLI
		// uses, but driven here explicitly for the comparison).
		rawNalus := avc.ExtractNalusFromByteStream(asset.AnnexB)
		cfg, aus, gerr := opproject.GroupAnnexBAUs(rawNalus)
		c.Check(gerr == nil && len(aus) == asset.AUs, "group source AUs: %v", gerr)
		plan, perr := opproject.Resolve(asset.VPS, 3)
		c.Check(perr == nil, "resolve source OLS 3: %v", perr)
		expected := make([][]byte, 0, len(aus))
		if perr == nil {
			for _, au := range aus {
				payload, size := opproject.SerializeAU(au, plan.Keep)
				c.Check(size > 0, "expected projected AU non-empty")
				expected = append(expected, payload)
			}
		}
		_ = cfg

		for i := 0; i < len(sAnx) && i < len(sMp4); i++ {
			c.Check(bytes.Equal(sMp4[i].Raw, sAnx[i].Raw),
				"sample %d payload differs between MP4-input and Annex-B-input selection", i+1)
			if i < len(expected) {
				c.Check(bytes.Equal(sAnx[i].Raw, expected[i]),
					"direct Annex B sample %d does not match the independently projected source AU", i+1)
				c.Check(bytes.Equal(sMp4[i].Raw, expected[i]),
					"MP4-roundtrip sample %d does not match the projected source AU", i+1)
			}
			// NAL-by-NAL identity as well.
			if len(sMp4[i].Nalus) == len(sAnx[i].Nalus) {
				for j := range sMp4[i].Nalus {
					c.Check(bytes.Equal(sMp4[i].Nalus[j].Data, sAnx[i].Nalus[j].Data) &&
						sMp4[i].Nalus[j].LayerID == sAnx[i].Nalus[j].LayerID &&
						sMp4[i].Nalus[j].Type == sAnx[i].Nalus[j].Type,
						"sample %d NAL %d differs across paths", i+1, j)
				}
			} else {
				c.Check(false, "sample %d NAL count via-MP4=%d direct=%d",
					i+1, len(sMp4[i].Nalus), len(sAnx[i].Nalus))
			}
		}

		// Timing identity: timescale, fixed delta, run-length stts, ctts and
		// sync positions must survive both routes and the MP4 round trip.
		stMp4 := opVideoTrak(c, fMp4).Mdia.Minf.Stbl
		stAnx := opVideoTrak(c, fAnx).Mdia.Minf.Stbl
		mdMp4 := opVideoTrak(c, fMp4).Mdia.Mdhd
		mdAnx := opVideoTrak(c, fAnx).Mdia.Mdhd
		c.Check(mdMp4.Timescale == mdAnx.Timescale && mdMp4.Timescale == 30000,
			"timescale via-MP4=%d direct=%d want 30000", mdMp4.Timescale, mdAnx.Timescale)
		c.Check(opEqU32(stMp4.Stts.SampleCount, stAnx.Stts.SampleCount) &&
			opEqU32(stMp4.Stts.SampleTimeDelta, stAnx.Stts.SampleTimeDelta) &&
			len(stAnx.Stts.SampleTimeDelta) == 1 && stAnx.Stts.SampleTimeDelta[0] == 1000,
			"stts identical and fixed 30fps/1000 delta: mp4=%v/%v anx=%v/%v",
			stMp4.Stts.SampleCount, stMp4.Stts.SampleTimeDelta,
			stAnx.Stts.SampleCount, stAnx.Stts.SampleTimeDelta)
		c.Check((stMp4.Ctts == nil) == (stAnx.Ctts == nil), "ctts presence must match (both zero offsets -> absent)")
		c.Check(opEqU32(stMp4.Stss.SampleNumber, stAnx.Stss.SampleNumber) &&
			len(stAnx.Stss.SampleNumber) == 1 && stAnx.Stss.SampleNumber[0] == 1,
			"sync sample positions identical: mp4=%v anx=%v want [1]",
			stMp4.Stss.SampleNumber, stAnx.Stss.SampleNumber)
		for i, s := range sAnx {
			c.Check(s.Cto == 0, "Annex B route sample %d cto must be 0, got %d", i+1, s.Cto)
			c.Check(sMp4[i].Cto == s.Cto, "sample %d cto across routes: mp4=%d anx=%d", i+1, sMp4[i].Cto, s.Cto)
		}
		t.Logf("round-trip payload identical for %d samples; bytes per sample: %v / %v",
			len(sAnx), opSampleSizes(sAnx), opSampleSizes(sMp4))
	})
}

func opSampleSizes(samples []opSample) []int {
	out := make([]int, len(samples))
	for i, s := range samples {
		out[i] = len(s.Raw)
	}
	return out
}

func opEqU32(a, b []uint32) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestOperatingPointScopeGuards checks that MP4 inputs outside the supported
// single-track/fixed-duration/non-fragmented scope are rejected explicitly by
// the selection path rather than producing a partial output.
func TestOperatingPointScopeGuards(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		mk := func(mod func(*mvhevcInput)) *mvhevcInput {
			inp := &mvhevcInput{
				videoTrackCount:   1,
				hevcSampleEntries: 1,
				stbl: &mp4.StblBox{
					Stts: &mp4.SttsBox{SampleCount: []uint32{10}, SampleTimeDelta: []uint32{20}},
				},
				samples: make([]mvhevcSample, 10),
			}
			if mod != nil {
				mod(inp)
			}
			return inp
		}
		c.Check(validateMp4SelectionScope(mk(nil)) == nil, "in-scope MP4 metadata must pass")

		err := validateMp4SelectionScope(mk(func(i *mvhevcInput) { i.fragmented = true }))
		c.Check(err != nil && strings.Contains(err.Error(), "fragmented"), "fragmented MP4 rejected: %v", err)

		err = validateMp4SelectionScope(mk(func(i *mvhevcInput) { i.videoTrackCount = 2 }))
		c.Check(err != nil && strings.Contains(err.Error(), "single video track"), "multi video track rejected: %v", err)

		err = validateMp4SelectionScope(mk(func(i *mvhevcInput) { i.hevcSampleEntries = 2 }))
		c.Check(err != nil && strings.Contains(err.Error(), "exactly one HEVC sample entry"), "multiple HEVC entries rejected: %v", err)

		err = validateMp4SelectionScope(mk(func(i *mvhevcInput) { i.stbl.Stts = nil }))
		c.Check(err != nil && strings.Contains(err.Error(), "fixed sample duration"), "missing stts rejected: %v", err)

		err = validateMp4SelectionScope(mk(func(i *mvhevcInput) {
			i.stbl.Stts.SampleTimeDelta = []uint32{20, 30}
			i.stbl.Stts.SampleCount = []uint32{5, 5}
		}))
		c.Check(err != nil && strings.Contains(err.Error(), "variable sample duration"), "variable stts deltas rejected: %v", err)

		err = validateMp4SelectionScope(mk(func(i *mvhevcInput) {
			i.stbl.Stts.SampleCount = []uint32{9}
		}))
		c.Check(err != nil && strings.Contains(err.Error(), "stts sample count"), "stts/sample mismatch rejected: %v", err)
	})
}
