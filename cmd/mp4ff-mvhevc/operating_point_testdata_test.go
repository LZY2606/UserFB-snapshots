package main

// Synthetic MV-HEVC material for the operating-point tests. Every parameter
// set and the VPS are produced with an EBSP bit writer (bits.EBSPWriter), not
// by hand-assembling parsed structs. The material deliberately uses the four
// non-contiguous nuh_layer_id values 0, 2, 5 and 7.

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"os"
	"path/filepath"
	"testing"

	"github.com/Eyevinn/mp4ff/bits"
	"github.com/Eyevinn/mp4ff/hevc"
)

// genLayerIDs are the non-contiguous nuh_layer_id values of the synthetic VPS.
var genLayerIDs = []byte{0, 2, 5, 7}

// naluHeader builds the two-byte HEVC NAL unit header.
func naluHeader(nalType hevc.NaluType, layerID, tid byte) []byte {
	return []byte{
		byte(nalType) << 1,
		(layerID << 3) | (tid + 1),
	}
}

// writePTL writes a profile_tier_level() with maxSubLayersMinus1 == 0. When
// profilePresentFlag is set, the full general profile block is emitted; only
// the level idc differs between the five PTL records, so oinf PTL references
// can be told apart in the tests.
func writePTL(w *bits.EBSPWriter, profilePresent bool, level byte) {
	if profilePresent {
		w.Write(0, 2)               // general_profile_space
		w.Write(0, 1)               // general_tier_flag
		w.Write(1, 5)               // general_profile_idc (Main)
		w.Write(0, 32)              // general_profile_compatibility_flags
		w.Write(0x900000000000, 48) // progressive + frame-only constraint flags
	}
	w.Write(uint(level), 8) // general_level_idc
}

// buildSyntheticVPS writes a four-layer MV-HEVC VPS with five layer sets and
// six output layer sets. The additional OLS 5 reuses layer set 1
// ({nuh_layer_id 0,2}); OLS 3 outputs only layer 7 but needs 0, 2 and 5 to
// decode it, and layer 5 is an unrelated side branch for OLS 1.
func buildSyntheticVPS(t *testing.T) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)

	// NAL unit header: VPS, nuh_layer_id 0, nuh_temporal_id_plus1 1.
	w.Write(0, 1)                   // forbidden_zero_bit
	w.Write(uint(hevc.NALU_VPS), 6) // nal_unit_type
	w.Write(0, 6)                   // nuh_layer_id
	w.Write(1, 3)                   // nuh_temporal_id_plus1

	w.Write(0, 4)       // vps_video_parameter_set_id
	w.Write(1, 1)       // vps_base_layer_internal_flag
	w.Write(1, 1)       // vps_base_layer_available_flag
	w.Write(3, 6)       // vps_max_layers_minus1 (4 layers)
	w.Write(0, 3)       // vps_max_sub_layers_minus1
	w.Write(1, 1)       // vps_temporal_id_nesting_flag
	w.Write(0xffff, 16) // vps_reserved_0xffff_16bits

	writePTL(w, true, 30) // source PTL index 0

	w.Write(1, 1)       // vps_sub_layer_ordering_info_present_flag
	w.WriteExpGolomb(3) // max_dec_pic_buffering_minus1
	w.WriteExpGolomb(0) // max_num_reorder_pics
	w.WriteExpGolomb(0) // max_latency_increase_plus1

	w.Write(7, 6)       // vps_max_layer_id
	w.WriteExpGolomb(4) // vps_num_layer_sets_minus1 (5 layer sets)
	layerSetMembers := [][]byte{
		{0},          // layer set 0
		{0, 2},       // layer set 1
		{0, 2, 5},    // layer set 2
		{0, 2, 5, 7}, // layer set 3 (5 is unnecessary when only 7 is displayed)
		{0, 2, 7},    // layer set 4 (7 with its dependencies, without the side branch)
	}
	for i := 1; i < len(layerSetMembers); i++ {
		members := map[byte]bool{}
		for _, id := range layerSetMembers[i] {
			members[id] = true
		}
		for j := byte(0); j <= 7; j++ {
			if members[j] {
				w.Write(1, 1) // layer_id_included_flag
			} else {
				w.Write(0, 1)
			}
		}
	}

	w.Write(0, 1) // vps_timing_info_present_flag
	w.Write(1, 1) // vps_extension_flag
	w.StuffByteWithZeros()

	// ---- vps_extension() ----
	writePTL(w, false, 31) // extension PTL 0 -> source PTL index 1

	w.Write(0, 1) // splitting_flag
	for i := 0; i < 16; i++ {
		if i == 1 { // scalability dimension type 1 = view_order_index
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
	}
	w.Write(2, 3) // dimension_id_len_minus1 = 2 -> 3-bit view order indices

	w.Write(1, 1) // nuh_layer_id_present_flag
	viewOrder := map[byte]byte{2: 1, 5: 2, 7: 3}
	for i := 1; i <= 3; i++ {
		layerID := genLayerIDs[i]
		w.Write(uint(layerID), 6)            // layer_id_in_nuh
		w.Write(uint(viewOrder[layerID]), 3) // dimension id (view order index)
	}
	w.Write(0, 4) // view_id_len

	// Direct dependency flags, in VPS layer index order:
	// layer 2 -> {0}; layer 5 -> {0,2}; layer 7 -> {0,2} (not 5).
	dependencies := map[byte][]byte{
		2: {0},
		5: {0, 2},
		7: {0, 2},
	}
	for i := byte(1); i <= 3; i++ {
		layerID := genLayerIDs[i]
		deps := map[byte]bool{}
		for _, d := range dependencies[layerID] {
			deps[d] = true
		}
		for j := byte(0); j < i; j++ {
			if deps[genLayerIDs[j]] {
				w.Write(1, 1)
			} else {
				w.Write(0, 1)
			}
		}
	}

	w.Write(0, 1) // vps_sub_layers_max_minus1_present_flag
	w.Write(0, 1) // max_tid_ref_present_flag
	w.Write(1, 1) // default_ref_layers_active_flag

	w.WriteExpGolomb(4) // vps_num_profile_tier_level_minus1 -> 5 PTL records
	for _, level := range []byte{32, 33, 34} {
		w.Write(1, 1) // profile_present_flag
		writePTL(w, true, level)
	}

	// Five layer sets and two additional OLSs. OLS 5 and OLS 6 both reuse layer
	// set 1, but with different display layers, necessary layers and PTL index.
	w.WriteExpGolomb(2) // num_add_olss -> 7 OLSs from 5 layer sets
	w.Write(2, 2)       // default_output_layer_idc = 2 (flags always signalled)

	// Output-layer flags per OLS, indexed by the layer-set position. Only the
	// listed layers are displayed; the others remain necessary decoding layers.
	outputFlags := map[int][]bool{
		1: {false, true},               // OLS 1 on LS 1: display layer 2 only
		2: {false, false, true},        // OLS 2 on LS 2: display layer 5 only
		3: {false, false, false, true}, // OLS 3 on LS 3: display layer 7 only; layer 5 is in the set but unnecessary
		4: {false, false, true},        // OLS 4 on LS 4: display layer 7 with its dependency chain only
		5: {true, true},                // additional OLS 5 on LS 1: display both views
		6: {true, false},               // additional OLS 6 on LS 1: base view only; layer 2 is present but unnecessary
	}
	for ols := 0; ols <= 6; ols++ {
		if ols == 0 {
			continue // OLS 0 reads no bits
		}
		if ols == 5 || ols == 6 {
			// layer_set_idx_for_ols_minus1: numLayerSets > 2, so this is signalled.
			w.Write(0, 2) // both refer to layer set 1
		}
		for _, flag := range outputFlags[ols] {
			if flag {
				w.Write(1, 1)
			} else {
				w.Write(0, 1)
			}
		}
		// profile_tier_level_idx for every necessary layer; five PTL records need
		// ceilLog2(5) == 3 bits each. The necessary positions mirror F-13: for
		// OLS 3, layer-set position 2 (layer 5) is not necessary and gets none.
		necessaryPos := map[int][]int{
			1: {0, 1},
			2: {0, 1, 2},
			3: {0, 1, 3},
			4: {0, 1, 2},
			5: {0, 1},
			6: {0}, // only the independent base layer is necessary
		}[ols]
		// PTL index equals the layer-set position, so OLS 3's necessary positions
		// {0,1,3} reference source PTLs 0, 1 and 3 (levels 30, 31, 33).
		for _, j := range necessaryPos {
			w.Write(uint(j), 3)
		}
		// alt_output_layer_flag is read only with one output layer that has
		// reference layers (F.7.3.2.1.1). OLS 5 has two output layers and OLS 6's
		// only output layer (layer 0) has no reference layers.
		if ols != 5 && ols != 6 {
			w.Write(0, 1)
		}
	}

	// One rep_format shared by every layer: 64x64, 4:2:0, 8-bit.
	w.WriteExpGolomb(0) // vps_num_rep_formats_minus1
	w.Write(64, 16)     // pic_width_luma_samples
	w.Write(64, 16)     // pic_height_luma_samples
	w.Write(1, 1)       // chroma_and_bit_depth_vps_present_flag
	w.Write(1, 2)       // chroma_format_idc (4:2:0)
	w.Write(0, 4)       // bit_depth_luma_minus8
	w.Write(0, 4)       // bit_depth_chroma_minus8
	w.Write(0, 1)       // conformance_window_vps_flag

	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("VPS writer: %v", err)
	}
	return buf.Bytes()
}

// buildTwoLayerSetVPS writes a two-layer VPS with exactly two layer sets and
// one additional OLS. Because numLayerSets == 2, the additional OLS omits
// layer_set_idx_for_ols_minus1 and the index is inferred to be layer set 1.
func buildTwoLayerSetVPS(t *testing.T) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	w.Write(0, 1)
	w.Write(uint(hevc.NALU_VPS), 6)
	w.Write(0, 6)
	w.Write(1, 3)

	w.Write(0, 4) // vps id
	w.Write(1, 1) // base layer internal
	w.Write(1, 1) // base layer available
	w.Write(1, 6) // max layers minus1 -> 2 layers
	w.Write(0, 3)
	w.Write(1, 1)
	w.Write(0xffff, 16)
	writePTL(w, true, 40)
	w.Write(1, 1)
	w.WriteExpGolomb(1)
	w.WriteExpGolomb(0)
	w.WriteExpGolomb(0)
	w.Write(1, 6)       // max layer id
	w.WriteExpGolomb(1) // num layer sets minus1 -> 2 layer sets
	w.Write(1, 1)       // LS 1 includes layer 0
	w.Write(1, 1)       // LS 1 includes layer 1
	w.Write(0, 1)       // no timing info
	w.Write(1, 1)       // extension flag
	w.StuffByteWithZeros()

	writePTL(w, false, 41) // single extension PTL
	w.Write(0, 1)          // splitting flag
	for i := 0; i < 16; i++ {
		if i == 1 {
			w.Write(1, 1)
		} else {
			w.Write(0, 1)
		}
	}
	w.Write(2, 3) // dimension id length 3 bits
	w.Write(1, 1) // nuh layer id present
	w.Write(1, 6) // layer 1 nuh id
	w.Write(1, 3) // view order index 1
	w.Write(0, 4) // view id len
	w.Write(1, 1) // layer 1 depends on layer 0
	w.Write(0, 1) // sub layers max present
	w.Write(0, 1) // max tid ref present
	w.Write(1, 1) // default ref layers active
	// base_layer_internal provides ext PTL 0 unconditionally; with
	// vps_num_profile_tier_level_minus1 == 1 there are exactly two source PTL
	// indices (base + one extension), so each PTL idx below uses one bit.
	w.WriteExpGolomb(1)
	w.WriteExpGolomb(1) // num add olss -> 3 OLSs from 2 layer sets
	w.Write(2, 2)       // default output layer idc 2 (flags always signalled)
	// OLS 1: display layer 1 only; PTL idx (1 bit) for both necessary layers.
	w.Write(0, 1)
	w.Write(1, 1)
	w.Write(0, 1) // layer 0 PTL idx
	w.Write(1, 1) // layer 1 PTL idx
	w.Write(0, 1) // alt output layer flag
	// Additional OLS 2: layer_set_idx is omitted (numLayerSets == 2); display
	// both layers, again with one PTL idx bit per necessary layer.
	w.Write(1, 1)
	w.Write(1, 1)
	w.Write(0, 1)
	w.Write(1, 1)
	// One shared rep format.
	w.WriteExpGolomb(0)
	w.Write(32, 16)
	w.Write(32, 16)
	w.Write(1, 1)
	w.Write(1, 2)
	w.Write(0, 4)
	w.Write(0, 4)
	w.Write(0, 1)
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("two-layer-set VPS writer: %v", err)
	}
	return buf.Bytes()
}

// buildBaseSPS writes a standalone base-layer SPS matching the 64x64 rep format.
func buildBaseSPS(t *testing.T) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	w.Write(0, 1)
	w.Write(uint(hevc.NALU_SPS), 6)
	w.Write(0, 6) // nuh_layer_id 0
	w.Write(1, 3) // temporal id plus 1

	w.Write(0, 4) // sps_video_parameter_set_id
	w.Write(0, 3) // sps_max_sub_layers_minus1
	w.Write(1, 1) // sps_temporal_id_nesting_flag
	writePTL(w, true, 30)
	w.WriteExpGolomb(0)  // sps_seq_parameter_set_id
	w.WriteExpGolomb(1)  // chroma_format_idc
	w.WriteExpGolomb(64) // pic_width_in_luma_samples
	w.WriteExpGolomb(64) // pic_height_in_luma_samples
	w.Write(0, 1)        // conformance_window_flag
	w.WriteExpGolomb(0)  // bit_depth_luma_minus8
	w.WriteExpGolomb(0)  // bit_depth_chroma_minus8
	w.WriteExpGolomb(0)  // log2_max_pic_order_cnt_lsb_minus4
	w.Write(1, 1)        // sub_layer_ordering_info_present_flag
	w.WriteExpGolomb(0)  // max_dec_pic_buffering_minus1
	w.WriteExpGolomb(0)  // max_num_reorder_pics
	w.WriteExpGolomb(0)  // max_latency_increase_plus1
	w.WriteExpGolomb(0)  // log2_min_luma_coding_block_size_minus3
	w.WriteExpGolomb(3)  // log2_diff_max_min_luma_coding_block_size (CtbLog2SizeY 6)
	w.WriteExpGolomb(0)  // log2_min_luma_transform_block_size_minus2
	w.WriteExpGolomb(0)  // log2_diff_max_min_luma_transform_block_size
	w.WriteExpGolomb(0)  // max_transform_hierarchy_depth_inter
	w.WriteExpGolomb(0)  // max_transform_hierarchy_depth_intra
	w.Write(0, 1)        // scaling_list_enabled_flag
	w.Write(0, 1)        // amp_enabled_flag
	w.Write(0, 1)        // sample_adaptive_offset_enabled_flag
	w.Write(0, 1)        // pcm_enabled_flag
	w.WriteExpGolomb(0)  // num_short_term_ref_pic_sets
	w.Write(0, 1)        // long_term_ref_pics_present_flag
	w.Write(0, 1)        // sps_temporal_mvp_enabled_flag
	w.Write(0, 1)        // strong_intra_smoothing_enabled_flag
	w.Write(0, 1)        // vui_parameters_present_flag
	w.Write(0, 1)        // sps_extension_present_flag
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("base SPS writer: %v", err)
	}
	return buf.Bytes()
}

// buildEnhSPS writes a multilayer extension SPS for an enhancement layer. It
// signals no profile, size or bit depth itself; those are inherited from the
// VPS rep format.
func buildEnhSPS(t *testing.T, layerID byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	w.Write(0, 1)
	w.Write(uint(hevc.NALU_SPS), 6)
	w.Write(uint(layerID), 6)
	w.Write(1, 3)

	w.Write(0, 4)       // sps_video_parameter_set_id
	w.Write(7, 3)       // sps_ext_or_max_sub_layers_minus1 == 7 -> multilayer extension
	w.WriteExpGolomb(0) // sps_seq_parameter_set_id
	w.Write(0, 1)       // sps_update_representation_format_flag
	w.WriteExpGolomb(0) // log2_max_pic_order_cnt_lsb_minus4
	w.WriteExpGolomb(0) // log2_min_luma_coding_block_size_minus3
	w.WriteExpGolomb(3) // log2_diff_max_min_luma_coding_block_size
	w.WriteExpGolomb(0) // log2_min_luma_transform_block_size_minus2
	w.WriteExpGolomb(0) // log2_diff_max_min_luma_transform_block_size
	w.WriteExpGolomb(0) // max_transform_hierarchy_depth_inter
	w.WriteExpGolomb(0) // max_transform_hierarchy_depth_intra
	w.Write(0, 1)       // scaling_list_enabled_flag
	w.Write(0, 1)       // amp_enabled_flag
	w.Write(0, 1)       // sample_adaptive_offset_enabled_flag
	w.Write(0, 1)       // pcm_enabled_flag
	w.WriteExpGolomb(0) // num_short_term_ref_pic_sets
	w.Write(0, 1)       // long_term_ref_pics_present_flag
	w.Write(0, 1)       // sps_temporal_mvp_enabled_flag
	w.Write(0, 1)       // strong_intra_smoothing_enabled_flag
	w.Write(0, 1)       // vui_parameters_present_flag
	w.Write(0, 1)       // sps_extension_present_flag
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("enh SPS writer: %v", err)
	}
	return buf.Bytes()
}

// buildPPS writes a minimal PPS whose ids both resolve to 0.
func buildPPS(t *testing.T, layerID byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	w.Write(0, 1)
	w.Write(uint(hevc.NALU_PPS), 6)
	w.Write(uint(layerID), 6)
	w.Write(1, 3)

	w.WriteExpGolomb(0) // pps_pic_parameter_set_id
	w.WriteExpGolomb(0) // pps_seq_parameter_set_id
	w.Write(0, 1)       // dependent_slice_segments_enabled_flag
	w.Write(0, 1)       // output_flag_present_flag
	w.Write(0, 3)       // num_extra_slice_header_bits
	w.Write(0, 1)       // sign_data_hiding_enabled_flag
	w.Write(0, 1)       // cabac_init_present_flag
	w.WriteExpGolomb(0) // num_ref_idx_l0_default_active_minus1
	w.WriteExpGolomb(0) // num_ref_idx_l1_default_active_minus1
	w.Write(0, 1)       // init_qp_minus26 (signed golomb 0)
	w.Write(0, 1)       // constrained_intra_pred_flag
	w.Write(0, 1)       // transform_skip_enabled_flag
	w.Write(0, 1)       // cu_qp_delta_enabled_flag
	w.Write(0, 1)       // cb_qp_offset
	w.Write(0, 1)       // cr_qp_offset
	w.Write(0, 1)       // slice_chroma_qp_offsets_present_flag
	w.Write(0, 1)       // weighted_pred_flag
	w.Write(0, 1)       // weighted_bipred_flag
	w.Write(0, 1)       // transquant_bypass_enabled_flag
	w.Write(0, 1)       // tiles_enabled_flag
	w.Write(0, 1)       // entropy_coding_sync_enabled_flag
	w.Write(0, 1)       // loop_filter_across_slices_enabled_flag
	w.Write(0, 1)       // deblocking_filter_control_present_flag
	w.Write(0, 1)       // pps_scaling_list_data_present_flag
	w.Write(0, 1)       // lists_modification_present_flag
	w.WriteExpGolomb(0) // log2_parallel_merge_level_minus2
	w.Write(0, 1)       // slice_segment_header_extension_present_flag
	w.Write(0, 1)       // pps_extension_present_flag
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("PPS writer: %v", err)
	}
	return buf.Bytes()
}

// buildSEI writes a prefix or suffix SEI NAL unit with a one-byte payload that
// is unique per picture and layer, so AU ownership can be checked byte-for-byte.
func buildSEI(t *testing.T, prefix bool, layerID, payload byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	w := bits.NewEBSPWriter(&buf)
	nalType := hevc.NALU_SEI_SUFFIX
	if prefix {
		nalType = hevc.NALU_SEI_PREFIX
	}
	w.Write(0, 1)
	w.Write(uint(nalType), 6)
	w.Write(uint(layerID), 6)
	w.Write(1, 3)
	w.Write(5, 8) // payloadType (user data unregistered is 5; content is irrelevant here)
	w.Write(1, 8) // payloadSize
	w.Write(uint(payload), 8)
	w.WriteRbspTrailingBits()
	if err := w.AccError(); err != nil {
		t.Fatalf("SEI writer: %v", err)
	}
	return buf.Bytes()
}

// buildSlice writes a VCL slice NAL unit with placeholder (non-decoded) bytes.
// firstSlice sets first_slice_segment_in_pic_flag, the top payload bit.
func buildSlice(nalType hevc.NaluType, layerID byte, firstSlice bool, payloadTag byte) []byte {
	hdr := naluHeader(nalType, layerID, 0)
	firstByte := byte(0)
	if firstSlice {
		firstByte = 0x80
	}
	return append(append([]byte{}, hdr...), firstByte, payloadTag, payloadTag^0x0f, 0x11)
}

// syntheticStream bundles the generated parameter sets and access units.
type syntheticStream struct {
	vps              []byte
	baseSPS          []byte
	enhSPS           map[byte][]byte
	basePPS          []byte
	enhPPS           map[byte][]byte
	accessUnits      [][][]byte
	annexB           []byte
	nalCountPerLayer map[byte]int
	picCount         int
}

// generateSyntheticStream builds the full Annex B bitstream and returns both
// the structured access units and the Annex B byte stream. Each access unit
// carries an AUD, per-layer prefix SEI, two slices per layer (multi-slice),
// and per-layer suffix SEI; an EOS closes the last picture.
func generateSyntheticStream(t *testing.T) *syntheticStream {
	t.Helper()
	vps := buildSyntheticVPS(t)
	baseSPS := buildBaseSPS(t)
	basePPS := buildPPS(t, 0)
	enhSPS := map[byte][]byte{}
	enhPPS := map[byte][]byte{}
	for _, layerID := range genLayerIDs[1:] {
		enhSPS[layerID] = buildEnhSPS(t, layerID)
		enhPPS[layerID] = buildPPS(t, layerID)
	}

	const picCount = 4
	var accessUnits [][][]byte
	var annexB bytes.Buffer
	writeAnnexB := func(nalu []byte) {
		annexB.Write([]byte{0, 0, 0, 1})
		annexB.Write(nalu)
	}
	// Parameter sets precede the pictures.
	for _, nalu := range [][]byte{vps, baseSPS, basePPS} {
		writeAnnexB(nalu)
	}
	for _, layerID := range genLayerIDs[1:] {
		writeAnnexB(enhSPS[layerID])
		writeAnnexB(enhPPS[layerID])
	}

	nalCountPerLayer := map[byte]int{}
	for pic := 0; pic < picCount; pic++ {
		var au [][]byte
		add := func(nalu []byte, layerID byte) {
			au = append(au, nalu)
			nalCountPerLayer[layerID]++
		}
		sliceType := hevc.NALU_TRAIL_R
		if pic == 0 {
			sliceType = hevc.NALU_IDR_W_RADL
		}
		// The AUD opens the access unit.
		add(append(append([]byte{}, naluHeader(hevc.NALU_AUD, 0, 0)...), 0), 0)
		for _, layerID := range genLayerIDs {
			add(buildSEI(t, true, layerID, 0xB0+byte(pic)), layerID)
			add(buildSlice(sliceType, layerID, true, byte(pic)), layerID)
			add(buildSlice(sliceType, layerID, false, byte(pic)+0x40), layerID)
		}
		for _, layerID := range genLayerIDs {
			add(buildSEI(t, false, layerID, 0xD0+byte(pic)), layerID)
		}
		for _, nalu := range au {
			writeAnnexB(nalu)
		}
		accessUnits = append(accessUnits, au)
	}
	// End of sequence closes the last access unit without crossing its boundary.
	writeAnnexB(append(append([]byte{}, naluHeader(hevc.NALU_EOS, 0, 0)...), 0, 0))
	nalCountPerLayer[0]++ // the EOS is a layer-0 NAL of the last access unit

	path := filepath.Join(t.TempDir(), "synthetic.hevc")
	if err := os.WriteFile(path, annexB.Bytes(), 0o644); err != nil {
		t.Fatal(err)
	}
	return &syntheticStream{
		vps:              vps,
		baseSPS:          baseSPS,
		enhSPS:           enhSPS,
		basePPS:          basePPS,
		enhPPS:           enhPPS,
		accessUnits:      accessUnits,
		annexB:           annexB.Bytes(),
		nalCountPerLayer: nalCountPerLayer,
		picCount:         picCount,
	}
}

// lengthPrefixedNals walks a sample's 4-byte length-prefixed NAL units and
// returns them in order. It is the tests' independent sample reader.
func lengthPrefixedNals(t *testing.T, sample []byte) [][]byte {
	t.Helper()
	var nals [][]byte
	pos := 0
	for pos < len(sample) {
		if pos+4 > len(sample) {
			t.Fatalf("truncated NAL length at %d", pos)
		}
		n := int(binary.BigEndian.Uint32(sample[pos : pos+4]))
		pos += 4
		if n < 2 || pos+n > len(sample) {
			t.Fatalf("bad NAL length %d at %d (sample %d bytes)", n, pos-4, len(sample))
		}
		nals = append(nals, sample[pos:pos+n])
		pos += n
	}
	return nals
}

// logLayerCounts prints per-layer NAL counts, the human-readable example output
// of what the selection removes.
func logLayerCounts(t *testing.T, label string, samples [][]byte) {
	t.Helper()
	counts := map[byte]int{}
	for _, s := range samples {
		for _, nalu := range lengthPrefixedNals(t, s) {
			counts[hevc.GetNaluLayerID(nalu[:2])]++
		}
	}
	t.Logf("%s: %s", label, formatLayerCounts(counts))
}

// logSourceLayerCounts prints the per-layer NAL counts counted while the
// synthetic Annex B stream was generated (the selection input).
func logSourceLayerCounts(t *testing.T, label string, counts map[byte]int) {
	t.Helper()
	t.Logf("%s: %s", label, formatLayerCounts(counts))
}

func formatLayerCounts(counts map[byte]int) string {
	var ids []byte
	for id := range counts {
		ids = append(ids, id)
	}
	for i := 0; i < len(ids); i++ {
		for j := i + 1; j < len(ids); j++ {
			if ids[j] < ids[i] {
				ids[i], ids[j] = ids[j], ids[i]
			}
		}
	}
	var b bytes.Buffer
	for _, id := range ids {
		fmt.Fprintf(&b, " layer%d=%d", id, counts[id])
	}
	return b.String()
}
