package opproject

import (
	"bytes"
	"encoding/hex"
	"fmt"

	"github.com/Eyevinn/mp4ff/bits"
	"github.com/Eyevinn/mp4ff/hevc"
)

// Demo layer layout: four non-contiguous nuh_layer_ids at VPS layer positions
// 0..3. The dependency tree is 2 -> 0, 5 -> 2 (side branch), 7 -> 2 (selected
// top layer). View order indices: layer 0 is view 0, layer 2 view 1, layer 5
// view 2, layer 7 shares view 1 with layer 2.
var DemoLayerIDs = []byte{0, 2, 5, 7}
var demoViewIDs = []byte{0, 1, 2, 1}

// Known-valid base SPS/PPS bytes (1920x1080 Main profile) used by the muxer
// when it extracts picture dimensions from the base SPS.
const demoBaseSPSHex = "420101016000000300900000030000030078a00502016965959a4932bc05a80808082000000300200000030321"
const demoBasePPSHex = "4401c172b46240"

// DemoConfig controls the generated demo stream. The zero value is not used;
// use DefaultDemoConfig for the full multi-slice/SEI scenario.
type DemoConfig struct {
	NumAUs         int            // number of access units (default 2)
	WithAUD        bool           // emit an AUD at the start of each AU
	WithBoundary   bool           // emit EOS/EOB after the last AU
	MultiSliceBase bool           // emit two base-layer slices in AU 0
	WithSEI        bool           // emit prefix/suffix SEI with markers
	OmitConfig     map[byte]bool  // omit SPS+PPS for these layer ids
	OmitVCL        map[int][]byte // AU index -> layer ids whose VCL is omitted
}

// DefaultDemoConfig returns the full scenario: 2 AUs, AUD, EOS/EOB,
// multi-slice base picture in AU 0 and prefix/suffix SEI for every layer.
func DefaultDemoConfig() DemoConfig {
	return DemoConfig{
		NumAUs:         2,
		WithAUD:        true,
		WithBoundary:   true,
		MultiSliceBase: true,
		WithSEI:        true,
	}
}

// DemoStream is the generated Annex B material and its parsed VPS.
type DemoStream struct {
	AnnexB   []byte
	VPSBytes []byte
	VPS      *hevc.VPS
	AUs      int
}

// BuildDemoVPS writes the four-layer VPS with an independent bit writer. It
// contains 2 layer sets (LS0 = {0}, LS1 = {0,2,5,7}) and 4 OLSs:
//
//	OLS 0 -> LS0, output {0}
//	OLS 1 -> LS1, output {0,2,5,7} (all layers)
//	OLS 2 -> additional OLS reusing LS1 (layer_set_idx field omitted:
//	         numLayerSets == 2 gives a 0-bit field), output only layer 5
//	OLS 3 -> additional OLS reusing LS1 (same omitted field), output only
//	         layer 7, necessary closure {0,2,7}
func BuildDemoVPS() ([]byte, *hevc.VPS, error) {
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)

	// NAL unit header: VPS (type 32), nuh_layer_id 0, temporal_id_plus1 1.
	w.Write(uint(hevc.NALU_VPS)<<9|1, 16)

	// Base VPS syntax (ISO/IEC 23008-2 7.3.2.1).
	w.Write(0, 4)           // vps_video_parameter_set_id
	w.Write(1, 1)           // vps_base_layer_internal_flag
	w.Write(1, 1)           // vps_base_layer_available_flag
	w.Write(3, 6)           // vps_max_layers_minus1 = 3 -> 4 layers
	w.Write(0, 3)           // vps_max_sub_layers_minus1
	w.Write(1, 1)           // vps_temporal_id_nesting_flag
	w.Write(0xffff, 16)     // vps_reserved_0xffff_16bits
	writeDemoPTL(w, 1, 120) // header PTL = source PTL index 0
	w.Write(0, 1)           // vps_sub_layer_ordering_info_present_flag
	w.WriteExpGolomb(0)     // max_dec_pic_buffering_minus1[0]
	w.WriteExpGolomb(0)     // max_num_reorder_pics[0]
	w.WriteExpGolomb(0)     // max_latency_increase_plus1[0]
	w.Write(7, 6)           // vps_max_layer_id = 7 (non-contiguous ids 0,2,5,7)
	w.WriteExpGolomb(1)     // vps_num_layer_sets_minus1 = 1 -> 2 layer sets

	// layer_id_included_flag[1][j] for j = 0..7: LS1 contains 0,2,5,7.
	for j := byte(0); j <= 7; j++ {
		included := j == 0 || j == 2 || j == 5 || j == 7
		if included {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
	}

	w.Write(0, 1)                 // vps_timing_info_present_flag
	w.Write(1, 1)                 // vps_extension_flag
	for w.NrBitsInBuffer() != 0 { // vps_extension alignment (ones)
		w.Write(1, 1)
	}

	// vps_extension() starts here.
	// Optional PTL for the base layer internal representation: parsed with
	// profilePresentFlag=false, so only general_level_idc is present. This
	// becomes source PTL index 1 in the oinf PTL table.
	w.Write(150, 8) // early extension PTL level_idc = 150

	w.Write(0, 1)             // splitting_flag
	for i := 0; i < 16; i++ { // scalability_mask: only bit 1 (view_order_index)
		if i == 1 {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
	}
	w.Write(2, 3) // dimension_id_len_minus1[0] = 2 -> 3-bit dimension ids

	w.Write(1, 1) // vps_nuh_layer_id_present_flag
	for i := 1; i <= 3; i++ {
		w.Write(uint(DemoLayerIDs[i]), 6) // LayerIdInNuh[i]
		w.Write(uint(demoViewIDs[i]), 3)  // DimensionId[i][0] (view order index)
	}

	w.Write(0, 4) // view_id_len = 0 (no explicit view_id_val list)

	// Direct dependency flags among VPS layer positions (i > j).
	dep := func(i, j int) bool {
		return (i == 1 && j == 0) || // layer 2 depends on layer 0
			(i == 2 && j == 1) || // layer 5 depends on layer 2 (side branch)
			(i == 3 && j == 1) // layer 7 depends on layer 2 (not on layer 5)
	}
	for i := 1; i <= 3; i++ {
		for j := 0; j < i; j++ {
			if dep(i, j) {
				w.Write(1, 1)
			} else {
				w.Write(0, 1)
			}
		}
	}
	// Exactly one independent layer (position 0), so num_add_layer_sets is absent.

	w.Write(1, 1) // vps_sub_layers_max_minus1_present_flag
	for i := 0; i < 4; i++ {
		w.Write(0, 3) // sub_layers_vps_max_minus1[i] = 0
	}
	w.Write(0, 1) // max_tid_ref_present_flag
	w.Write(0, 1) // default_ref_layers_active_flag

	// Extension profile tier levels: vps_num_profile_tier_level_minus1 = 2
	// => NumProfileTierLevel = 3 (source PTL indices 0..2). Because
	// base_layer_internal is set, the loop starts at index 2 and writes one
	// full PTL record (source PTL index 2).
	w.WriteExpGolomb(2)
	w.Write(1, 1)           // profile_present_flag[2]
	writeDemoPTL(w, 6, 140) // loop PTL: profile_idc=6, level_idc=140

	// Output layer sets: numLayerSets = 2 (> 1), so num_add_olss and
	// default_output_layer_idc are present.
	w.WriteExpGolomb(2) // num_add_olss = 2 (OLS 2 and OLS 3)
	w.Write(2, 2)       // default_output_layer_idc = 2: all output flags signalled

	// OLS 0: implicit LS0 {0}; no syntax bits are written for i == 0.

	// OLS 1: i=1 is an implicit OLS for LS1. Output flags for the 4 LS1
	// entries in list order [0,2,5,7]: every layer is output.
	for range DemoLayerIDs {
		w.Write(1, 1)
	}
	// profile_tier_level_idx for the 4 necessary layers (2-bit values).
	w.Write(1, 2) // layer 0 -> source PTL 1 (early base-internal PTL)
	w.Write(2, 2) // layer 2 -> source PTL 2 (loop PTL)
	w.Write(2, 2) // layer 5 -> source PTL 2
	w.Write(2, 2) // layer 7 -> source PTL 2
	// numOutputLayers == 4, so no alt_output_layer_flag.

	// OLS 2: additional OLS reusing LS1. layer_set_idx_for_ols_minus1 has
	// ceil(Log2(vps_num_layer_sets_minus1=1)) = 0 bits and is omitted; the
	// inferred reference is layer set 1. Output only LS1 list position j=2
	// (nuh_layer_id 5, the side branch).
	w.Write(0, 1) // j=0 (layer 0) not output
	w.Write(0, 1) // j=1 (layer 2) not output
	w.Write(1, 1) // j=2 (layer 5) output
	w.Write(0, 1) // j=3 (layer 7) not output
	// Necessary layers are j=0,1,2; PTL indices in j order.
	w.Write(1, 2) // layer 0 -> PTL 1
	w.Write(2, 2) // layer 2 -> PTL 2
	w.Write(2, 2) // layer 5 -> PTL 2
	w.Write(0, 1) // alt_output_layer_flag (single output with refs)

	// OLS 3: additional OLS reusing LS1, same omitted mapping field. Output
	// only j=3 (nuh_layer_id 7); closure is {0,2,7}. Note layer 2 references
	// source PTL index 0 here (the VPS header PTL), unlike OLS 2 where it
	// referenced PTL 2: the same layer set's OLSs may differ in PTL index.
	w.Write(0, 1) // j=0 (layer 0) not output
	w.Write(0, 1) // j=1 (layer 2) not output
	w.Write(0, 1) // j=2 (layer 5) not output
	w.Write(1, 1) // j=3 (layer 7) output
	// Necessary layers are j=0,1,3; PTL indices in j order.
	w.Write(1, 2) // layer 0 -> PTL 1
	w.Write(0, 2) // layer 2 -> PTL 0 (header PTL, different content)
	w.Write(2, 2) // layer 7 -> PTL 2
	w.Write(0, 1) // alt_output_layer_flag

	// Rep formats: one 1920x1080 4:2:0 8-bit format shared by all layers.
	w.WriteExpGolomb(0) // num_rep_formats_minus1 = 0 -> 1 rep format
	w.Write(1920, 16)   // pic_width_luma_samples
	w.Write(1080, 16)   // pic_height_luma_samples
	w.Write(1, 1)       // chroma_and_bit_depth_vps_present_flag
	w.Write(1, 2)       // chroma_format_idc = 1 (4:2:0)
	w.Write(0, 4)       // bit_depth_luma_minus8 = 0
	w.Write(0, 4)       // bit_depth_chroma_minus8 = 0
	w.Write(0, 1)       // conformance_window_vps_flag
	// NumRepFormats == 1: no rep_format_idx_present flag and no index reads.

	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		return nil, nil, fmt.Errorf("write demo VPS: %w", err)
	}
	vpsBytes := buf.Bytes()
	vps, err := hevc.ParseVPSNALUnit(vpsBytes)
	if err != nil {
		return nil, nil, fmt.Errorf("generated demo VPS does not parse: %w", err)
	}
	return vpsBytes, vps, nil
}

func writeDemoPTL(w *bits.EBSPWriter, profileIDC, levelIDC uint) {
	w.Write(0, 2)           // general_profile_space
	w.Write(0, 1)           // general_tier_flag
	w.Write(profileIDC, 5)  // general_profile_idc
	w.Write(0x60000000, 32) // general_profile_compatibility_flags
	w.Write(0x9000, 16)     // general_constraint_indicator_flags (high 16)
	w.Write(0, 32)          // ... (low 32)
	w.Write(levelIDC, 8)    // general_level_idc
}

// DemoAnnexB builds the full demo Annex B stream for the given config.
func DemoAnnexB(cfg DemoConfig) (*DemoStream, error) {
	if cfg.NumAUs <= 0 {
		cfg.NumAUs = 2
	}
	vpsBytes, vps, err := BuildDemoVPS()
	if err != nil {
		return nil, err
	}
	baseSPS, err := hex.DecodeString(demoBaseSPSHex)
	if err != nil {
		return nil, err
	}
	basePPS, err := hex.DecodeString(demoBasePPSHex)
	if err != nil {
		return nil, err
	}

	var out bytes.Buffer
	writeNAL := func(nalu []byte) {
		out.Write([]byte{0, 0, 0, 1})
		out.Write(nalu)
	}

	// Parameter sets (moved to decoder configuration by the muxer).
	writeNAL(vpsBytes)
	writeNAL(baseSPS)
	writeNAL(basePPS)
	for _, lid := range DemoLayerIDs[1:] { // enhancement layers 2, 5, 7
		if cfg.OmitConfig[lid] {
			continue
		}
		writeNAL(buildParamNAL(hevc.NALU_SPS, lid, []byte{0x01, 0x02, 0x03, lid, 0x04, 0x05}))
		writeNAL(buildParamNAL(hevc.NALU_PPS, lid, []byte{0xc1, 0x72, 0x40, lid}))
	}

	for au := 0; au < cfg.NumAUs; au++ {
		auTag := fmt.Sprintf("AU%d", au+1)
		syncAU := au == 0

		if cfg.WithAUD {
			writeNAL(buildAUD())
		}
		if cfg.WithSEI {
			writeNAL(buildSEI(true, 0, auTag+"-PRE-BASE"))
		}

		// Base layer picture: AU 0 is an IDR with two slices when requested;
		// later AUs are trailing pictures with one (or two) slices.
		baseType := hevc.NALU_TRAIL_R
		if syncAU {
			baseType = hevc.NALU_IDR_W_RADL
		}
		omit := cfg.OmitVCL[au]
		baseOmitted := containsLayer(omit, 0)
		if !baseOmitted {
			writeNAL(buildSliceNAL(baseType, 0, true, byte(0x10+au)))
			if cfg.MultiSliceBase && syncAU {
				writeNAL(buildSliceNAL(baseType, 0, false, byte(0x20+au)))
			}
		}

		// Enhancement layers in id order, each with its own prefix SEI
		// immediately before its picture (enhancement prefix belongs to the
		// following same-layer image in this AU).
		for _, lid := range DemoLayerIDs[1:] {
			if containsLayer(omit, lid) {
				continue
			}
			if cfg.WithSEI {
				writeNAL(buildSEI(true, lid, fmt.Sprintf("%s-PRE-L%d", auTag, lid)))
			}
			sliceType := hevc.NALU_TRAIL_R
			if syncAU && lid == 2 {
				sliceType = hevc.NALU_CRA // one IRAP enhancement picture
			}
			writeNAL(buildSliceNAL(sliceType, lid, true, byte(0x30+au*8+int(lid))))
		}

		if cfg.WithSEI {
			writeNAL(buildSEI(false, 0, auTag+"-SUF"))
		}
	}

	if cfg.WithBoundary {
		writeNAL(buildBoundaryNAL(hevc.NALU_EOS))
		writeNAL(buildBoundaryNAL(hevc.NALU_EOB))
	}

	return &DemoStream{
		AnnexB:   out.Bytes(),
		VPSBytes: vpsBytes,
		VPS:      vps,
		AUs:      cfg.NumAUs,
	}, nil
}

// DefaultDemoStream is the full scenario used by the tests and example.
func DefaultDemoStream() (*DemoStream, error) {
	return DemoAnnexB(DefaultDemoConfig())
}

func containsLayer(list []byte, lid byte) bool {
	for _, l := range list {
		if l == lid {
			return true
		}
	}
	return false
}

// NALHeader builds the 2-byte HEVC NAL unit header for a type and layer id
// with nuh_temporal_id_plus1 = 1 (temporal id 0).
func NALHeader(typ hevc.NaluType, layerID byte) []byte {
	h := uint16(uint(typ)<<9) | uint16(layerID)<<3 | 1
	return []byte{byte(h >> 8), byte(h)}
}

func buildParamNAL(typ hevc.NaluType, layerID byte, payload []byte) []byte {
	return append(NALHeader(typ, layerID), payload...)
}

func buildAUD() []byte {
	// aud_pic_type (3 bits, 0) followed by rbsp_trailing_bits (1 + zeros).
	return append(NALHeader(hevc.NALU_AUD, 0), 0x10)
}

func buildBoundaryNAL(typ hevc.NaluType) []byte {
	return append(NALHeader(typ, 0), 0x80)
}

func buildSliceNAL(typ hevc.NaluType, layerID byte, firstSlice bool, tag byte) []byte {
	firstByte := byte(0x00)
	if firstSlice {
		firstByte = 0x80 // first_slice_segment_in_pic_flag
	}
	// Placeholder slice header + payload; the muxer never decodes pixels.
	return append(NALHeader(typ, layerID), firstByte, tag, 0x01, 0x02, 0x03, layerID)
}

// demoSEIUUID is a fixed 16-byte user-data-unregistered UUID prefix.
var demoSEIUUID = []byte{0x4f, 0x70, 0x65, 0x72, 0x61, 0x74, 0x69, 0x6f,
	0x6e, 0x50, 0x6f, 0x69, 0x6e, 0x74, 0x2d, 0x31}

func buildSEI(prefix bool, layerID byte, marker string) []byte {
	typ := hevc.NALU_SEI_SUFFIX
	if prefix {
		typ = hevc.NALU_SEI_PREFIX
	}
	msg := append(append([]byte{}, demoSEIUUID...), []byte(marker)...)
	nalu := NALHeader(typ, layerID)
	nalu = append(nalu, 0x05) // payload_type = user_data_unregistered (5)
	if len(msg) >= 255 {
		// The markers used by the demo are short; keep the helper honest.
		nalu = append(nalu, 0xff, byte(len(msg)-255))
	} else {
		nalu = append(nalu, byte(len(msg))) // payload_size
	}
	nalu = append(nalu, msg...)
	nalu = append(nalu, 0x80) // rbsp_trailing_bits
	return nalu
}
