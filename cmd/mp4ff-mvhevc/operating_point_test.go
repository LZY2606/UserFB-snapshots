package main

// Operating-point selection tests for mp4ff-mvhevc add -ols.
//
// The fixture VPS is produced by the small independent bit writer below
// (syntax elements written bit by bit, RBSP emulation-prevention escaping
// done locally) and then parsed back with hevc.ParseVPSNALUnit; the tests
// never construct a parsed hevc.VPS struct for the main fixture. The stream
// uses four non-contiguous nuh_layer_ids (0, 2, 5, 7), two layer sets with
// numLayerSets=2 plus additional OLSs that reuse layer set 1 without
// layer_set_idx_for_ols bits, an OLS that displays only layer 7 while its
// closure is {0, 2, 7}, and the unrelated layer-5 branch. The same stream
// carries multi-slice pictures and prefix/suffix SEI with AU markers.

import (
	"bytes"
	"fmt"
	"io"
	"math/bits"
	"os"
	"path/filepath"
	"reflect"
	"strings"
	"testing"

	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
	"github.com/Eyevinn/mp4ff/task_support/taskcheck"
)

// opFixtureLayers are the four non-contiguous nuh_layer_ids in VPS layer
// position order (VPS position 0..3 maps to these ids).
var opFixtureLayers = []byte{0, 2, 5, 7}

// opBitWriter is a tiny independent MSB-first bit writer for generating VPS,
// SPS and PPS NAL units. It accumulates RBSP bytes; opEscapeEBSP adds the
// start-code emulation prevention bytes afterwards.
type opBitWriter struct {
	out []byte
	v   uint64
	n   int
}

func (w *opBitWriter) write(v uint64, n int) {
	if n == 0 {
		return
	}
	w.v = (w.v << n) | (v & (1<<uint(n) - 1))
	w.n += n
	for w.n >= 8 {
		w.n -= 8
		w.out = append(w.out, byte((w.v>>uint(w.n))&0xff))
	}
	w.v &= (1 << uint(w.n)) - 1
}

func (w *opBitWriter) flag(f bool) {
	if f {
		w.write(1, 1)
	} else {
		w.write(0, 1)
	}
}

// ue writes an unsigned Exp-Golomb code for codeNum v.
func (w *opBitWriter) ue(v uint64) {
	cn := v + 1
	lz := bits.Len64(cn) - 1
	w.write(0, lz)
	w.write(cn, lz+1)
}

func (w *opBitWriter) alignOnes() {
	for w.n != 0 {
		w.write(1, 1)
	}
}

func (w *opBitWriter) trailing() {
	w.write(1, 1)
	if w.n != 0 {
		w.write(0, 8-w.n)
	}
}

func (w *opBitWriter) bytes() []byte {
	return append([]byte(nil), w.out...)
}

// opEscapeEBSP inserts emulation prevention bytes (0x03 after 00 00 when the
// next byte is 0..3) into an RBSP payload.
func opEscapeEBSP(rbsp []byte) []byte {
	out := make([]byte, 0, len(rbsp)+2)
	zeros := 0
	for _, b := range rbsp {
		if zeros >= 2 && b <= 3 {
			out = append(out, 0x03)
			zeros = 0
		}
		out = append(out, b)
		if b == 0 {
			zeros++
		} else {
			zeros = 0
		}
	}
	return out
}

// opStartNAL writes the 2-byte HEVC NAL header as the first 16 bits:
// forbidden_zero_bit=0, nal_unit_type, nuh_layer_id, nuh_temporal_id_plus1=1.
func opStartNAL(w *opBitWriter, typ hevc.NaluType, layer byte) {
	w.write((uint64(typ)<<9)|(uint64(layer)<<3)|1, 16)
}

func opFinishNAL(w *opBitWriter) []byte {
	return opEscapeEBSP(w.bytes())
}

// opMakeNAL assembles a NAL from an explicit header and an RBSP payload.
func opMakeNAL(typ hevc.NaluType, layer byte, rbsp []byte) []byte {
	hdr := []byte{byte(typ)<<1 | (layer >> 5), ((layer & 0x1f) << 3) | 0x01}
	return append(append([]byte{}, hdr...), opEscapeEBSP(rbsp)...)
}

// opWritePTLFull writes a complete profile_tier_level() with
// profilePresentFlag=1 and maxNumSubLayersMinus1=0.
func opWritePTLFull(w *opBitWriter, level byte) {
	w.write(0, 2)           // general_profile_space
	w.flag(false)           // general_tier_flag
	w.write(1, 5)           // general_profile_idc = Main
	w.write(0x60000000, 32) // general_profile_compatibility_flags
	w.write(0x9000, 16)     // general_constraint_indicator_flags[0..15]
	w.write(0, 32)          // ...[16..47]
	w.write(uint64(level), 8)
}

// buildOpVPS writes the test VPS with the designed four-layer / four-OLS
// structure. The byte layout follows hevc.ParseVPSNALUnit's read sequence.
func buildOpVPS() []byte {
	w := &opBitWriter{}
	opStartNAL(w, hevc.NALU_VPS, 0)

	// Base VPS syntax (ISO/IEC 23008-2 7.3.2.1).
	w.write(0, 4)         // vps_video_parameter_set_id
	w.flag(true)          // vps_base_layer_internal_flag
	w.flag(true)          // vps_base_layer_available_flag
	w.write(3, 6)         // vps_max_layers_minus1 = 3 (4 VPS layer positions)
	w.write(0, 3)         // vps_max_sub_layers_minus1
	w.flag(true)          // vps_temporal_id_nesting_flag
	w.write(0xffff, 16)   // vps_reserved_0xffff_16bits
	opWritePTLFull(w, 30) // source PTL[0]: Main, level_idc 30
	w.flag(true)          // vps_sub_layer_ordering_info_present_flag
	w.ue(0)               // vps_max_dec_pic_buffering_minus1
	w.ue(0)               // vps_max_num_reorder_pics
	w.ue(0)               // vps_max_latency_increase_plus1
	w.write(7, 6)         // vps_max_layer_id = 7 (non-contiguous ids up to 7)
	w.ue(1)               // vps_num_layer_sets_minus1 = 1 -> 2 layer sets
	// layer_id_included_flag[1][j] for j = 0..7: LS1 = {0,2,5,7}.
	for j := byte(0); j <= 7; j++ {
		w.flag(j == 0 || j == 2 || j == 5 || j == 7)
	}
	w.flag(false) // vps_timing_info_present_flag
	w.flag(true)  // vps_extension_flag
	w.alignOnes()

	// vps_extension() (Annex F.7.3.2.1.1).
	// Base-layer-internal PTL before the scalability mask: profilePresent is
	// false here, so only general_level_idc (source PTL[1] = 40).
	w.write(40, 8)
	w.flag(false) // splitting_flag
	for i := 0; i < 16; i++ {
		w.flag(i == 1) // scalability_mask_flag: only view_order_index (type 1)
	}
	w.write(3, 3) // dimension_id_len_minus1[0] = 3 -> 4-bit dimension ids
	w.flag(true)  // vps_nuh_layer_id_present_flag
	// VPS layer position 1 -> nuh_layer_id 2, view_order_index 1.
	w.write(2, 6)
	w.write(1, 4)
	// VPS layer position 2 -> nuh_layer_id 5 (the unrelated side branch), view 2.
	w.write(5, 6)
	w.write(2, 4)
	// VPS layer position 3 -> nuh_layer_id 7 (the target display layer), view 3.
	w.write(7, 6)
	w.write(3, 4)
	w.write(0, 4) // view_id_len = 0

	// Direct dependency flags [i][j] for i=1..3, j=0..i-1:
	//   pos1(id2) depends on pos0(id0)
	//   pos2(id5) depends on pos0(id0), not on pos1
	//   pos3(id7) does not depend on pos0 directly, depends on pos1(id2),
	//   and not on pos2(id5)  -> closure of id7 is {7,2,0}.
	w.flag(true)  // [1][0]
	w.flag(true)  // [2][0]
	w.flag(false) // [2][1]
	w.flag(false) // [3][0]
	w.flag(true)  // [3][1]
	w.flag(false) // [3][2]

	w.flag(true)  // vps_sub_layers_max_minus1_present_flag
	w.write(0, 3) // pos0 (id0) max sub layers minus1 = 0 -> maxTid 0
	w.write(1, 3) // pos1 (id2) = 1 -> maxTid 1
	w.write(2, 3) // pos2 (id5) = 2 -> maxTid 2
	w.write(1, 3) // pos3 (id7) = 1 -> maxTid 1
	w.flag(false) // max_tid_ref_present_flag
	w.flag(false) // default_ref_layers_active_flag

	w.ue(3) // vps_num_profile_tier_level_minus1 = 3 -> 4 source PTL records
	// Post-mask extension PTLs are each preceded by profile_present_flag.
	w.flag(true)
	opWritePTLFull(w, 60) // source PTL[2]: level_idc 60
	w.flag(true)
	opWritePTLFull(w, 120) // source PTL[3]: level_idc 120

	w.ue(2)       // vps_num_add_olss = 2 (OLS 2 and 3 reuse existing layer set 1)
	w.write(2, 2) // default_output_layer_idc = 2 -> output_layer_flag signalled for all OLS i>=1

	// OLS 0 -> layer set 0 (base only): no syntax bits, derived by the parser.

	// OLS 1 -> layer set 1 (implicit 1:1 mapping): all four layers output.
	for k := 0; k < 4; k++ {
		w.flag(true) // output_layer_flag[1][k] for LS1 order [0,2,5,7]
	}
	// profile_tier_level_idx[1][k] for the four necessary layers: [1,2,3,2].
	for _, idx := range []uint64{1, 2, 3, 2} {
		w.write(idx, 2) // ceilLog2(4) = 2 bits
	}

	// OLS 2 -> additional OLS reusing layer set 1. numLayerSets == 2, so
	// layer_set_idx_for_ols_minus1 has zero bits and is inferred (LS index 1).
	// Only the top layer id7 (in-set position k=3) is displayed.
	w.flag(false) // output_layer_flag[2][0] id0
	w.flag(false) // [2][1] id2
	w.flag(false) // [2][2] id5 (side branch)
	w.flag(true)  // [2][3] id7
	// PTL indices for necessary in-set positions k=0(id0), k=1(id2), k=3(id7):
	// source PTL [0,1,3] (levels 30, 40, 120).
	for _, idx := range []uint64{0, 1, 3} {
		w.write(idx, 2)
	}
	w.flag(false) // alt_output_layer_flag[2]: single output with direct refs

	// OLS 3 -> another additional OLS reusing layer set 1 (again no ls-idx
	// bits). Same layer set, different display/necessary/PTL assignment:
	// output id0 and id7; necessary closure {0,2,7}.
	w.flag(true)  // output_layer_flag[3][0] id0
	w.flag(false) // [3][1] id2
	w.flag(false) // [3][2] id5
	w.flag(true)  // [3][3] id7
	// PTL indices for necessary k=0,k=1,k=3: source PTL [2,0,1] (levels 60,30,40).
	for _, idx := range []uint64{2, 0, 1} {
		w.write(idx, 2)
	}
	// numOutputLayers == 2 -> no alt_output_layer_flag.

	w.ue(0)          // vps_num_rep_formats_minus1 = 0 -> one rep_format
	w.write(320, 16) // pic_width_luma_samples
	w.write(240, 16) // pic_height_luma_samples
	w.flag(true)     // chroma_and_bit_depth_vps_present_flag
	w.write(1, 2)    // chroma_format_idc = 1 (4:2:0)
	w.write(0, 4)    // bit_depth_luma_minus8
	w.write(0, 4)    // bit_depth_chroma_minus8
	w.flag(false)    // conformance_window_vps_flag
	// num_rep_formats == 1 -> no rep_format_idx_present_flag; RepFormatIdx
	// for layers 1..3 is inferred 0 (no bits).

	w.trailing()
	return opFinishNAL(w)
}

// buildOpSPS writes a minimal but parseable SPS for the given layer and size.
func buildOpSPS(layer byte, width, height uint32) []byte {
	w := &opBitWriter{}
	opStartNAL(w, hevc.NALU_SPS, layer)
	w.write(0, 4) // sps_video_parameter_set_id
	w.write(0, 3) // sps_max_sub_layers_minus1
	w.flag(true)  // sps_temporal_id_nesting_flag
	opWritePTLFull(w, 30)
	w.ue(0) // sps_seq_parameter_set_id
	w.ue(1) // chroma_format_idc
	w.ue(uint64(width))
	w.ue(uint64(height))
	w.flag(false) // conformance_window_flag
	w.ue(0)       // bit_depth_luma_minus8
	w.ue(0)       // bit_depth_chroma_minus8
	w.ue(0)       // log2_max_pic_order_cnt_lsb_minus4
	w.flag(true)  // sps_sub_layer_ordering_info_present_flag
	w.ue(4)       // sps_max_dec_pic_buffering_minus1
	w.ue(0)       // sps_max_num_reorder_pics
	w.ue(0)       // sps_max_latency_increase_plus1
	w.ue(0)       // log2_min_luma_coding_block_size_minus3
	w.ue(1)       // log2_diff_max_min_luma_coding_block_size
	w.ue(0)       // log2_min_luma_transform_block_size_minus2
	w.ue(0)       // log2_diff_max_min_luma_transform_block_size
	w.ue(0)       // max_transform_hierarchy_depth_inter
	w.ue(0)       // max_transform_hierarchy_depth_intra
	w.flag(false) // scaling_list_enabled_flag
	w.flag(false) // amp_enabled_flag
	w.flag(false) // sample_adaptive_offset_enabled_flag
	w.flag(false) // pcm_enabled_flag
	w.ue(0)       // num_short_term_ref_pic_sets
	w.flag(false) // long_term_ref_pics_present_flag
	w.flag(false) // sps_temporal_mvp_enabled_flag
	w.flag(false) // strong_intra_smoothing_enabled_flag
	w.flag(false) // vui_parameters_present_flag
	w.flag(false) // sps_extension_present_flag
	w.trailing()
	return opFinishNAL(w)
}

// buildOpPPS writes a minimal parseable PPS referencing SPS id 0.
func buildOpPPS(layer byte) []byte {
	w := &opBitWriter{}
	opStartNAL(w, hevc.NALU_PPS, layer)
	w.ue(0)       // pps_pic_parameter_set_id
	w.ue(0)       // pps_seq_parameter_set_id
	w.flag(false) // dependent_slice_segments_enabled_flag
	w.flag(false) // output_flag_present_flag
	w.write(0, 3) // num_extra_slice_header_bits
	w.flag(false) // sign_data_hiding_enabled_flag
	w.flag(false) // cabac_init_present_flag
	w.ue(0)       // num_ref_idx_l0_default_active_minus1
	w.ue(0)       // num_ref_idx_l1_default_active_minus1
	w.ue(0)       // init_qp_minus26 (signed golomb 0)
	w.flag(false) // constrained_intra_pred_flag
	w.flag(false) // transform_skip_enabled_flag
	w.flag(false) // cu_qp_delta_enabled_flag
	w.ue(0)       // pps_cb_qp_offset
	w.ue(0)       // pps_cr_qp_offset
	w.flag(false) // pps_slice_chroma_qp_offsets_present_flag
	w.flag(false) // weighted_pred_flag
	w.flag(false) // weighted_bipred_flag
	w.flag(false) // transquant_bypass_enabled_flag
	w.flag(false) // tiles_enabled_flag
	w.flag(false) // entropy_coding_sync_enabled_flag
	w.flag(false) // pps_loop_filter_across_slices_enabled_flag
	w.flag(false) // deblocking_filter_control_present_flag
	w.flag(false) // pps_scaling_list_data_present_flag
	w.flag(false) // lists_modification_present_flag
	w.ue(0)       // log2_parallel_merge_level_minus2
	w.flag(false) // slice_segment_header_extension_present_flag
	w.flag(false) // pps_extension_present_flag
	w.trailing()
	return opFinishNAL(w)
}

// buildOpAUD builds an Access Unit Delimiter NAL (layer 0).
func buildOpAUD(au int) []byte {
	w := &opBitWriter{}
	opStartNAL(w, hevc.NALU_AUD, 0)
	w.write(uint64(au%8), 3) // aud_pic_type (unused value)
	w.trailing()
	return opFinishNAL(w)
}

// buildOpSEI builds a user-data-unregistered-style SEI message carrying an
// ASCII marker that identifies AU index, layer and role. The tool never
// decodes SEI contents; the marker only makes AU membership independently
// verifiable from the raw bytes.
func buildOpSEI(typ hevc.NaluType, layer byte, au int, role string) []byte {
	var rbsp bytes.Buffer
	marker := fmt.Sprintf("OPSEI au=%d layer=%d role=%s", au, layer, role)
	payload := make([]byte, 16) // 16-byte placeholder "UUID" (zero run -> EP bytes)
	payload = append(payload, marker...)
	rbsp.WriteByte(5) // SEI payload_type = 5
	rbsp.WriteByte(byte(len(payload)))
	rbsp.Write(payload)
	rbsp.WriteByte(0x80) // rbsp_trailing_bits
	return opMakeNAL(typ, layer, rbsp.Bytes())
}

// buildOpSlice builds a placeholder VCL slice NAL. byte[2] carries
// first_slice_segment_in_pic_flag in its top bit; the remaining bytes are a
// deterministic marker (the muxer never decodes slice data).
func buildOpSlice(typ hevc.NaluType, layer byte, au, sliceIdx int, first bool) []byte {
	b0 := byte(0)
	if first {
		b0 |= 0x80
	}
	rbsp := []byte{b0, byte(au), layer, byte(sliceIdx), 'O', 'L', 'S', 'T', byte('0' + au%10), 0x80}
	return opMakeNAL(typ, layer, rbsp)
}

// opFixtureOpts controls the generated broken/edge-case variants.
type opFixtureOpts struct {
	numAU          int
	omitPS         map[byte]bool // omit SPS+PPS for these layers from the stream
	missingVCLInAU map[int]byte  // AU index -> layer whose VCL slices are removed
	noBoundaryNals bool          // omit trailing EOS/EOB
}

// opFixture is the generated Annex B material plus the ground-truth AU layout
// (the exact NAL bytes authored, in order).
type opFixture struct {
	dir  string
	path string
	vps  []byte
	aus  [][][]byte
	opts opFixtureOpts
}

// buildOpFixture writes the generated Annex B stream into dir and returns the
// fixture manifest. It is test-free so the example can reuse it.
func buildOpFixture(dir string, opts opFixtureOpts) (*opFixture, error) {
	if opts.numAU == 0 {
		opts.numAU = 3
	}
	fx := &opFixture{dir: dir, opts: opts}
	fx.vps = buildOpVPS()
	if _, err := hevc.ParseVPSNALUnit(fx.vps); err != nil {
		return nil, fmt.Errorf("generated VPS does not parse: %w", err)
	}

	baseSPS := buildOpSPS(0, 160, 120)
	parsedBaseSPS, err := hevc.ParseSPSNALUnit(baseSPS)
	if err != nil {
		return nil, fmt.Errorf("generated base SPS does not parse: %w", err)
	}
	if w, h := parsedBaseSPS.ImageSize(); w != 160 || h != 120 {
		return nil, fmt.Errorf("base SPS image size = %dx%d, want 160x120", w, h)
	}
	spsMap := map[uint32]*hevc.SPS{0: parsedBaseSPS}

	var stream bytes.Buffer
	writeSC := func(n []byte) {
		stream.Write([]byte{0, 0, 0, 1})
		stream.Write(n)
	}
	writeSC(fx.vps)

	for _, layer := range opFixtureLayers {
		sps := buildOpSPS(layer, 160, 120)
		pps := buildOpPPS(layer)
		if _, err := hevc.ParsePPSNALUnit(pps, spsMap); err != nil {
			return nil, fmt.Errorf("generated PPS for layer %d does not parse: %w", layer, err)
		}
		if !opts.omitPS[layer] {
			writeSC(sps)
			writeSC(pps)
		}
	}

	for au := 0; au < opts.numAU; au++ {
		var auNals [][]byte
		add := func(n []byte) {
			auNals = append(auNals, n)
			writeSC(n)
		}
		add(buildOpAUD(au))
		add(buildOpSEI(hevc.NALU_SEI_PREFIX, 0, au, "base-prefix"))

		baseType := hevc.NALU_TRAIL_R
		if au == 0 {
			baseType = hevc.NALU_IDR_W_RADL
		}
		add(buildOpSlice(baseType, 0, au, 0, true))
		if au == 0 {
			// Multi-slice base picture: second slice segment has first=0 and
			// must stay part of the same sample.
			add(buildOpSlice(baseType, 0, au, 1, false))
		}

		for _, layer := range []byte{2, 5, 7} {
			add(buildOpSEI(hevc.NALU_SEI_PREFIX, layer, au, fmt.Sprintf("enh-prefix-%d", layer)))
			sliceType := baseType
			if au == 0 {
				sliceType = hevc.NALU_IDR_W_RADL
			}
			if opts.missingVCLInAU[au] != layer {
				add(buildOpSlice(sliceType, layer, au, 0, true))
				if au == 0 && layer == 7 {
					// Multi-slice top enhancement picture.
					add(buildOpSlice(sliceType, layer, au, 1, false))
				}
			}
			if layer == 2 && au == 1 {
				add(buildOpSEI(hevc.NALU_SEI_SUFFIX, layer, au, "enh-suffix-2"))
			}
		}

		add(buildOpSEI(hevc.NALU_SEI_SUFFIX, 0, au, "base-suffix"))
		if au == 0 {
			add(buildOpSEI(hevc.NALU_SEI_SUFFIX, 7, au, "top-suffix-7"))
		}
		fx.aus = append(fx.aus, auNals)
	}

	if !opts.noBoundaryNals {
		writeSC(opMakeNAL(hevc.NALU_EOS, 0, []byte{0x80}))
		writeSC(opMakeNAL(hevc.NALU_EOB, 0, []byte{0x80}))
	}

	fx.path = filepath.Join(dir, "op.hevc")
	if err := os.WriteFile(fx.path, stream.Bytes(), 0o644); err != nil {
		return nil, err
	}
	return fx, nil
}

// writeOpFixture creates the fixture in a fresh test temp dir and fails the
// test on generator error.
func writeOpFixture(t *testing.T, opts opFixtureOpts) *opFixture {
	t.Helper()
	fx, err := buildOpFixture(t.TempDir(), opts)
	if err != nil {
		t.Fatalf("build fixture: %v", err)
	}
	return fx
}

// opRunAdd invokes the CLI add subcommand in-process and returns the captured
// log and error.
func opRunAdd(t *testing.T, args ...string) (string, error) {
	t.Helper()
	var buf bytes.Buffer
	err := run(append([]string{appName, "add"}, args...), &buf)
	return buf.String(), err
}

func opLayerOf(nalu []byte) byte {
	if len(nalu) < 2 {
		return 255
	}
	return hevc.ParseNaluHeader(nalu).LayerID
}

func opCountLayers(nalus [][]byte) map[byte]int {
	m := make(map[byte]int)
	for _, n := range nalus {
		m[opLayerOf(n)]++
	}
	return m
}

func opSampleLayerSet(sample [][]byte) map[byte]bool {
	m := make(map[byte]bool)
	for _, n := range sample {
		m[opLayerOf(n)] = true
	}
	return m
}

func opHasVCL(sample [][]byte, layer byte) bool {
	for _, n := range sample {
		if len(n) < 2 {
			continue
		}
		h := hevc.ParseNaluHeader(n)
		if h.LayerID == layer && h.Type <= nalTypeVCLMax {
			return true
		}
	}
	return false
}

func opFlatten(samples [][][]byte) [][]byte {
	var out [][]byte
	for _, s := range samples {
		out = append(out, s...)
	}
	return out
}

// opConcatSample concatenates the NAL byte slices of one sample (the NAL bytes
// as stored after length-prefix parsing; framing is compared separately).
func opConcatSample(sample [][]byte) []byte {
	var out []byte
	for _, n := range sample {
		out = append(out, n...)
	}
	return out
}

// opDecodeFile opens and decodes an MP4 for readback.
func opDecodeFile(t *testing.T, path string) (*mp4.File, *os.File) {
	t.Helper()
	fd, err := os.Open(path)
	if err != nil {
		t.Fatalf("open %s: %v", path, err)
	}
	f, err := mp4.DecodeFile(fd)
	if err != nil {
		_ = fd.Close()
		t.Fatalf("decode %s: %v", path, err)
	}
	return f, fd
}

func opVideoTrack(t *testing.T, f *mp4.File) *mp4.TrakBox {
	t.Helper()
	if f.Moov == nil {
		t.Fatal("decoded file has no moov")
	}
	for _, tr := range f.Moov.Traks {
		if tr.Mdia != nil && tr.Mdia.Hdlr != nil && tr.Mdia.Hdlr.HandlerType == "vide" {
			return tr
		}
	}
	t.Fatal("no video track in decoded MP4")
	return nil
}

// opReadSamples independently reads every sample of an output MP4 using stsz
// sizes and 4-byte NAL lengths, returning the NAL byte lists per sample.
func opReadSamples(t *testing.T, path string) [][][]byte {
	t.Helper()
	f, fd := opDecodeFile(t, path)
	defer fd.Close()
	tr := opVideoTrack(t, f)
	stbl := tr.Mdia.Minf.Stbl
	nr := tr.GetNrSamples()
	ranges, err := tr.GetRangesForSampleInterval(1, nr)
	if err != nil {
		t.Fatalf("sample ranges: %v", err)
	}
	var chunk []byte
	for _, r := range ranges {
		buf := make([]byte, r.Size)
		n, err := fd.ReadAt(buf, int64(r.Offset))
		if err != nil && err != io.EOF {
			t.Fatalf("read sample data: %v", err)
		}
		if n != len(buf) {
			t.Fatalf("short sample read: %d/%d", n, len(buf))
		}
		chunk = append(chunk, buf...)
	}
	out := make([][][]byte, 0, nr)
	off := 0
	for sn := uint32(1); sn <= nr; sn++ {
		sz := stbl.Stsz.GetSampleSize(int(sn))
		if off+int(sz) > len(chunk) {
			t.Fatalf("sample %d size %d beyond mdat data", sn, sz)
		}
		sd := chunk[off : off+int(sz)]
		off += int(sz)
		nals, err := parseLengthPrefixedNALs(sd, 4)
		if err != nil {
			t.Fatalf("parse sample %d NALs: %v", sn, err)
		}
		out = append(out, nals)
	}
	return out
}

// opReadVSE returns the HEVC visual sample entry of the first video track.
func opReadVSE(t *testing.T, path string) *mp4.VisualSampleEntryBox {
	t.Helper()
	f, fd := opDecodeFile(t, path)
	defer fd.Close()
	tr := opVideoTrack(t, f)
	stbl := tr.Mdia.Minf.Stbl
	for _, ch := range stbl.Stsd.Children {
		if vse, ok := ch.(*mp4.VisualSampleEntryBox); ok && vse.HvcC != nil {
			return vse
		}
	}
	t.Fatalf("no HEVC sample entry in %s", path)
	return nil
}

// opReadGroups decodes the oinf and linf sample group entries of the output.
func opReadGroups(t *testing.T, path string) (*mp4.OinfSampleGroupEntry, *mp4.LinfSampleGroupEntry) {
	t.Helper()
	f, fd := opDecodeFile(t, path)
	defer fd.Close()
	tr := opVideoTrack(t, f)
	stbl := tr.Mdia.Minf.Stbl
	var oinf *mp4.OinfSampleGroupEntry
	var linf *mp4.LinfSampleGroupEntry
	for _, ch := range stbl.Children {
		sgpd, ok := ch.(*mp4.SgpdBox)
		if !ok {
			continue
		}
		for _, e := range sgpd.SampleGroupEntries {
			switch x := e.(type) {
			case *mp4.OinfSampleGroupEntry:
				oinf = x
			case *mp4.LinfSampleGroupEntry:
				linf = x
			}
		}
	}
	return oinf, linf
}

// opTiming returns timescale, fixed sample delta, sample count and the
// per-sample composition offsets and sync sample numbers.
func opTiming(t *testing.T, path string) (timescale uint32, delta uint32, nr uint32, ctts []int32, sync []uint32) {
	t.Helper()
	f, fd := opDecodeFile(t, path)
	defer fd.Close()
	tr := opVideoTrack(t, f)
	stbl := tr.Mdia.Minf.Stbl
	timescale = tr.Mdia.Mdhd.Timescale
	if stbl.Stts != nil && len(stbl.Stts.SampleTimeDelta) > 0 {
		delta = stbl.Stts.SampleTimeDelta[0]
	}
	nr = tr.GetNrSamples()
	if stbl.Ctts != nil {
		for sn := uint32(1); sn <= nr; sn++ {
			ctts = append(ctts, stbl.Ctts.GetCompositionTimeOffset(sn))
		}
	}
	if stbl.Stss != nil {
		sync = append(sync, stbl.Stss.SampleNumber...)
	}
	return
}

func opSEIAuMarkers(sample [][]byte) []string {
	var markers []string
	for _, n := range sample {
		if len(n) < 2 {
			continue
		}
		h := hevc.ParseNaluHeader(n)
		if h.Type != hevc.NALU_SEI_PREFIX && h.Type != hevc.NALU_SEI_SUFFIX {
			continue
		}
		if i := bytes.Index(n, []byte("au=")); i >= 0 {
			end := i + 3
			for end < len(n) && n[end] >= '0' && n[end] <= '9' {
				end++
			}
			markers = append(markers, string(n[i:end]))
		}
	}
	return markers
}

// TestOperatingPointMapping verifies the four-index OLS/layer mapping, the
// independent closure derivation against VPS necessary-layer semantics and
// the projected oinf/linf content for every generated OLS.
func TestOperatingPointMapping(t *testing.T) {
	fx := writeOpFixture(t, opFixtureOpts{})
	taskcheck.Run(t, func(c *taskcheck.C) {
		vps, err := hevc.ParseVPSNALUnit(fx.vps)
		c.Check(err == nil, "parse generated bit-writer VPS: %v", err)
		if err != nil || vps.Extension == nil {
			return
		}
		ext := vps.Extension

		// --- The four indexes must be retained and not interchanged. ---
		c.Check(vps.GetNumLayers() == 4, "VPS layer count = %d, want 4", vps.GetNumLayers())
		gotNuh := []byte{ext.LayerIdInNuh[0], ext.LayerIdInNuh[1], ext.LayerIdInNuh[2], ext.LayerIdInNuh[3]}
		c.Check(reflect.DeepEqual(gotNuh, opFixtureLayers), "VPS position -> nuh_layer_id = %v, want %v", gotNuh, opFixtureLayers)
		c.Check(int(vps.NumLayerSetsMinus1) == 1, "NumLayerSetsMinus1 = %d, want 1 (2 layer sets)", vps.NumLayerSetsMinus1)
		c.Check(ext.NumOutputLayerSets == 4, "NumOutputLayerSets = %d, want 4", ext.NumOutputLayerSets)
		c.Check(ext.NumLayersInIdList[0] == 1, "layer set 0 has 1 layer")
		c.Check(ext.NumLayersInIdList[1] == 4, "layer set 1 has 4 layers")
		c.Check(reflect.DeepEqual(ext.LayerSetLayerIdList[1][:4], []byte{0, 2, 5, 7}),
			"layer set 1 nuh ids = %v, want [0 2 5 7]", ext.LayerSetLayerIdList[1][:4])
		gotMap := []int{ext.OlsLayerSetIdx[0], ext.OlsLayerSetIdx[1], ext.OlsLayerSetIdx[2], ext.OlsLayerSetIdx[3]}
		c.Check(reflect.DeepEqual(gotMap, []int{0, 1, 1, 1}), "OLS -> layer-set mapping = %v, want [0 1 1 1]", gotMap)
		// Cross-index consistency: OLS 2 -> LS 1 -> in-set position k=3 ->
		// VPS position 3 -> nuh_layer_id 7; reverse map agrees.
		c.Check(ext.OlsLayerSetIdx[2] == 1, "OLS 2 references layer set 1")
		c.Check(ext.LayerSetLayerIdList[1][3] == 7, "LS1 in-set position 3 is nuh id 7")
		c.Check(ext.LayerIdInNuh[3] == 7 && ext.LayerIdInVps[7] == 3,
			"VPS position 3 <-> nuh_layer_id 7 mapping is bijective")
		slice7 := buildOpSlice(hevc.NALU_TRAIL_R, 7, 0, 0, true)
		c.Check(hevc.ParseNaluHeader(slice7).LayerID == 7, "NAL header nuh_layer_id for id-7 slice parses as 7")
		c.Check(ext.SubLayersVpsMaxMinus1[0] == 0 && ext.SubLayersVpsMaxMinus1[1] == 1 &&
			ext.SubLayersVpsMaxMinus1[2] == 2 && ext.SubLayersVpsMaxMinus1[3] == 1,
			"per-layer vps_sub_layers_max_minus1 = [0 1 2 1], got [%d %d %d %d]",
			ext.SubLayersVpsMaxMinus1[0], ext.SubLayersVpsMaxMinus1[1],
			ext.SubLayersVpsMaxMinus1[2], ext.SubLayersVpsMaxMinus1[3])

		// --- Planner results for each source OLS. ---
		type wantPlan struct {
			ls      int
			retain  []byte
			output  []byte
			views   int
			opFlags []byte // 0/1 per OP layer in set order
			ptlLvls []byte // expected compacted PTL levels in emitted order
			ptlIdx  []byte // emitted PtlIdx per OP layer in set order
			linfTid []byte
		}
		wants := map[int]wantPlan{
			0: {ls: 0, retain: []byte{0}, output: []byte{0}, views: 1,
				opFlags: []byte{1}, ptlLvls: []byte{40}, ptlIdx: []byte{0}, linfTid: []byte{0}},
			// OLS1 source PTL indices [1,2,3,2] are compacted (src0/level30
			// is unreferenced) to emitted indices [0,1,2,1] and levels [40,60,120].
			1: {ls: 1, retain: []byte{0, 2, 5, 7}, output: []byte{0, 2, 5, 7}, views: 4,
				opFlags: []byte{1, 1, 1, 1}, ptlLvls: []byte{40, 60, 120}, ptlIdx: []byte{0, 1, 2, 1}, linfTid: []byte{0, 1, 2, 1}},
			2: {ls: 1, retain: []byte{0, 2, 7}, output: []byte{7}, views: 1,
				opFlags: []byte{0, 0, 1}, ptlLvls: []byte{30, 40, 120}, ptlIdx: []byte{0, 1, 2}, linfTid: []byte{0, 1, 1}},
			3: {ls: 1, retain: []byte{0, 2, 7}, output: []byte{0, 7}, views: 2,
				opFlags: []byte{1, 0, 1}, ptlLvls: []byte{60, 30, 40}, ptlIdx: []byte{0, 1, 2}, linfTid: []byte{0, 1, 1}},
		}
		for ols, want := range wants {
			sel, perr := planOperatingPoint(vps, ols)
			c.Check(perr == nil, "planOperatingPoint(%d): %v", ols, perr)
			if perr != nil {
				continue
			}
			c.Check(sel.olsIndex == ols, "OLS %d: selection keeps source OLS number", ols)
			c.Check(sel.layerSetIndex == want.ls, "OLS %d: layer-set index = %d, want %d", ols, sel.layerSetIndex, want.ls)
			c.Check(reflect.DeepEqual(sortedIDs(sel.retainedIDs), want.retain),
				"OLS %d: retained closure %v, want %v", ols, sortedIDs(sel.retainedIDs), want.retain)
			c.Check(reflect.DeepEqual(sortedIDs(sel.outputIDs), want.output),
				"OLS %d: output layers %v, want %v", ols, sortedIDs(sel.outputIDs), want.output)
			c.Check(sel.viewCount == want.views, "OLS %d: distinct output views = %d, want %d", ols, sel.viewCount, want.views)
			c.Check(sel.oinf != nil && len(sel.oinf.OperatingPoints) == 1, "OLS %d: exactly one oinf operating point", ols)
			if sel.oinf == nil {
				continue
			}
			op := sel.oinf.OperatingPoints[0]
			c.Check(int(op.OutputLayerSetIdx) == ols, "OLS %d: oinf output_layer_set_idx keeps source number %d", ols, ols)
			c.Check(len(op.Layers) == len(want.retain), "OLS %d: oinf layer count %d, want %d", ols, len(op.Layers), len(want.retain))
			var gotIDs, gotFlags, gotPTLIdx []byte
			for _, l := range op.Layers {
				gotIDs = append(gotIDs, l.LayerID)
				gotFlags = append(gotFlags, b2b(l.IsOutputLayer))
				gotPTLIdx = append(gotPTLIdx, l.PtlIdx)
				c.Check(int(l.PtlIdx) < len(sel.oinf.ProfileTierLevels),
					"OLS %d layer %d PtlIdx %d points at a carried PTL record (%d)", ols, l.LayerID, l.PtlIdx, len(sel.oinf.ProfileTierLevels))
			}
			c.Check(reflect.DeepEqual(gotIDs, want.retain), "OLS %d: oinf layer ids (set order) %v, want %v", ols, gotIDs, want.retain)
			c.Check(reflect.DeepEqual(gotFlags, want.opFlags), "OLS %d: output flags %v, want %v", ols, gotFlags, want.opFlags)
			c.Check(reflect.DeepEqual(gotPTLIdx, want.ptlIdx), "OLS %d: remapped PTL indices %v, want %v", ols, gotPTLIdx, want.ptlIdx)
			var gotLevels []byte
			for _, p := range sel.oinf.ProfileTierLevels {
				gotLevels = append(gotLevels, p.GeneralLevelIDC)
			}
			c.Check(reflect.DeepEqual(gotLevels, want.ptlLvls), "OLS %d: compacted PTL levels %v, want %v", ols, gotLevels, want.ptlLvls)
			c.Check(sel.linf != nil && len(sel.linf.Layers) == len(want.retain), "OLS %d: linf layer count", ols)
			if sel.linf != nil {
				var lids, tids []byte
				for _, l := range sel.linf.Layers {
					lids = append(lids, l.LayerID)
					tids = append(tids, l.MaxTemporalID)
					c.Check(l.SubLayerPresenceFlags == subLayerPresenceMask(l.MaxTemporalID),
						"OLS %d linf layer %d presence flags 0x%02x match maxTid %d", ols, l.LayerID, l.SubLayerPresenceFlags, l.MaxTemporalID)
				}
				c.Check(reflect.DeepEqual(lids, want.retain), "OLS %d: linf ids %v, want %v", ols, lids, want.retain)
				c.Check(reflect.DeepEqual(tids, want.linfTid), "OLS %d: linf maxTid %v, want %v (VPS temporal info沿用)", ols, tids, want.linfTid)
			}
		}

		// OLS 2 dependency table: only retained layers, direct refs filtered
		// to the closure, dimension ids from scalability mask bit 1.
		sel2, perr := planOperatingPoint(vps, 2)
		c.Check(perr == nil, "plan OLS 2 for dependency checks: %v", perr)
		if perr == nil {
			c.Check(sel2.oinf.ScalabilityMask == 0x0002, "scalability mask = 0x%04x, want 0x0002", sel2.oinf.ScalabilityMask)
			c.Check(len(sel2.oinf.DependencyLayers) == 3, "dependency layers = %d, want 3", len(sel2.oinf.DependencyLayers))
			wantDeps := []struct {
				id   byte
				refs []byte
				dims []byte
			}{
				{0, nil, []byte{0}},
				{2, []byte{0}, []byte{1}},
				{7, []byte{2}, []byte{3}},
			}
			for i, wd := range wantDeps {
				c.Check(i < len(sel2.oinf.DependencyLayers), "dep entry %d exists", i)
				if i >= len(sel2.oinf.DependencyLayers) {
					continue
				}
				d := sel2.oinf.DependencyLayers[i]
				c.Check(d.LayerID == wd.id, "dep[%d] id = %d, want %d", i, d.LayerID, wd.id)
				c.Check(reflect.DeepEqual(d.DependsOnLayers, wd.refs), "dep[%d] refs = %v, want %v", i, d.DependsOnLayers, wd.refs)
				c.Check(reflect.DeepEqual(d.DimensionIds, wd.dims), "dep[%d] dim ids = %v, want %v", i, d.DimensionIds, wd.dims)
			}
		}

		// --- Invalid OLS numbers are rejected. ---
		for _, bad := range []int{-1, 4, 99} {
			_, err := planOperatingPoint(vps, bad)
			c.Check(err != nil, "planOperatingPoint(%d) must fail", bad)
			if err != nil {
				c.Check(strings.Contains(err.Error(), "out of range") || strings.Contains(err.Error(), "non-negative"),
					"bad OLS %d error %q mentions range/non-negative", bad, err.Error())
			}
		}
		_, err = planOperatingPoint(nil, 0)
		c.Check(err != nil, "nil VPS must fail planning")

		// A selection whose closure lacks base layer 0 is explicitly unsupported.
		noBase := &hevc.VPS{MaxLayersMinus1: 1, Extension: &hevc.VPSExtension{
			NumOutputLayerSets:  1,
			OlsLayerSetIdx:      [8]int{0},
			NumLayersInIdList:   [8]int{1},
			LayerSetLayerIdList: [8][8]byte{{5}},
			LayerIdInNuh:        [8]byte{0, 5},
			LayerIdInVps:        [64]byte{5: 1},
			OutputLayerFlag:     [8][8]bool{{true}},
			NecessaryLayersFlag: [8][8]bool{{true}},
			NumProfileTierLevel: 1,
		}}
		_, err = planOperatingPoint(noBase, 0)
		c.Check(err != nil && strings.Contains(err.Error(), "base layer 0"), "closure without layer 0 rejected: %v", err)

		// A dependency pointing outside the OLS layer set is illegal.
		illegal := &hevc.VPS{MaxLayersMinus1: 1, Extension: &hevc.VPSExtension{
			NumOutputLayerSets:  1,
			OlsLayerSetIdx:      [8]int{0},
			NumLayersInIdList:   [8]int{2},
			LayerSetLayerIdList: [8][8]byte{{0, 7}},
			LayerIdInNuh:        [8]byte{0, 7},
			LayerIdInVps:        [64]byte{0: 0, 7: 1},
			OutputLayerFlag:     [8][8]bool{{false, true}},
			NecessaryLayersFlag: [8][8]bool{{false, true}},
			NumProfileTierLevel: 1,
			NumDirectRefLayers:  [64]byte{7: 1},
			IdDirectRefLayers:   [64][8]byte{7: {2}},
		}}
		_, err = planOperatingPoint(illegal, 0)
		c.Check(err != nil && strings.Contains(err.Error(), "illegal dependency"), "outside-set dependency rejected: %v", err)
	})
}

func b2b(b bool) byte {
	if b {
		return 1
	}
	return 0
}

// TestOperatingPointPayload runs the CLI on the generated stream, independently
// reads the produced MP4 NAL layers/config/groups and checks exact bytes, AU
// membership, multi-slice handling, error cases and the default all-layer
// comparison.
func TestOperatingPointPayload(t *testing.T) {
	fx := writeOpFixture(t, opFixtureOpts{})
	taskcheck.Run(t, func(c *taskcheck.C) {
		before := make(map[byte]int)
		for _, au := range fx.aus {
			for _, n := range au {
				before[opLayerOf(n)]++
			}
		}
		t.Logf("generated AU NAL counts before selection: layer0=%d layer2=%d layer5=%d layer7=%d",
			before[0], before[2], before[5], before[7])
		fmt.Printf("OP_FIXTURE_BEFORE layer_counts=%v\n", before)

		outPath := filepath.Join(fx.dir, "ols2.mp4")
		log, err := opRunAdd(t, "-fps", "30", "-ols", "2", fx.path, outPath)
		c.Check(err == nil, "add -ols 2 on generated stream: %v\nlog:\n%s", err, log)
		if err != nil {
			return
		}
		c.Check(strings.Contains(log, "Selected source OLS 2"), "log reports selected OLS 2, got:\n%s", log)

		samples := opReadSamples(t, outPath)
		c.Check(len(samples) == len(fx.aus), "sample/AU count %d preserved (source %d)", len(samples), len(fx.aus))

		// Exact per-AU byte/order projection against the authored manifest.
		for auIdx, auNals := range fx.aus {
			var expected [][]byte
			for _, n := range auNals {
				switch opLayerOf(n) {
				case 0, 2, 7:
					expected = append(expected, n)
				}
			}
			c.Check(auIdx < len(samples), "output has sample for AU %d", auIdx)
			if auIdx >= len(samples) {
				continue
			}
			got := samples[auIdx]
			c.Check(len(got) == len(expected), "AU %d kept NAL count %d, want %d", auIdx, len(got), len(expected))
			for i := range expected {
				if i >= len(got) {
					break
				}
				c.Check(bytes.Equal(got[i], expected[i]), "AU %d NAL %d bytes and relative order preserved", auIdx, i)
			}
			layers := opSampleLayerSet(got)
			c.Check(!layers[5], "AU %d: unrelated layer 5 NALs removed", auIdx)
			for _, L := range []byte{0, 2, 7} {
				c.Check(opHasVCL(got, L), "AU %d: retained layer %d has a picture NAL", auIdx, L)
			}
			// SEI markers must stay in their own AU: no marker from another AU.
			markers := opSEIAuMarkers(got)
			for _, m := range markers {
				c.Check(strings.HasPrefix(m, fmt.Sprintf("au=%d", auIdx)),
					"AU %d contains SEI marker %q from a different AU", auIdx, m)
			}
		}

		// Explicit cross-boundary SEI ownership checks on AU0.
		s0 := samples[0]
		s0Markers := strings.Join(opSEIAuMarkers(s0), ",")
		c.Check(strings.Contains(s0Markers, "au=0"), "AU0 carries its own prefix/suffix SEI markers: %s", s0Markers)
		c.Check(!strings.Contains(s0Markers, "au=1"), "AU0 must not carry AU1 prefix SEI: %s", s0Markers)
		var topSuffixFound bool
		for _, n := range s0 {
			if bytes.Contains(n, []byte("top-suffix-7")) {
				topSuffixFound = true
				c.Check(opLayerOf(n) == 7, "top suffix SEI keeps layer 7 header")
			}
		}
		c.Check(topSuffixFound, "AU0 layer-7 suffix SEI retained in AU0")

		// Multi-slice pictures do not become extra samples: AU0 retains the two
		// layer-7 slice segments with first_slice flags 1 and 0.
		var l7Slices [][]byte
		for _, n := range s0 {
			h := hevc.ParseNaluHeader(n)
			if h.LayerID == 7 && h.Type <= nalTypeVCLMax {
				l7Slices = append(l7Slices, n)
			}
		}
		c.Check(len(l7Slices) == 2, "AU0 layer7 has 2 slice segments (multi-slice preserved), got %d", len(l7Slices))
		if len(l7Slices) == 2 {
			c.Check(l7Slices[0][2]&0x80 != 0 && l7Slices[1][2]&0x80 == 0,
				"multi-slice first flags are 1 then 0")
		}
		// AUD is carried at the front of AU0 with its original bytes.
		c.Check(len(s0) > 0 && hevc.ParseNaluHeader(s0[0]).Type == hevc.NALU_AUD,
			"AU0 starts with the preserved AUD NAL, got type %v", hevc.ParseNaluHeader(s0[0]).Type)
		// EOS/EOB boundary NALs are not carried into samples.
		for i, s := range samples {
			for _, n := range s {
				ty := hevc.ParseNaluHeader(n).Type
				c.Check(ty != hevc.NALU_EOS && ty != hevc.NALU_EOB, "sample %d must not carry EOS/EOB NAL", i)
			}
		}

		after := opCountLayers(opFlatten(samples))
		t.Logf("projected MP4 sample NAL counts after -ols 2: layer0=%d layer2=%d layer5=%d layer7=%d",
			after[0], after[2], after[5], after[7])
		fmt.Printf("OP_FIXTURE_AFTER_OLS2 layer_counts=%v\n", after)
		c.Check(after[5] == 0, "no layer-5 NAL remains in projected payload")
		c.Check(after[0] == before[0] && after[2] == before[2] && after[7] == before[7],
			"retained layer NAL counts unchanged by filtering: before %v after %v", before, after)

		// --- Independent config readback: VPS bytes untouched, PS per layer. ---
		vse := opReadVSE(t, outPath)
		vpsNalus := vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)
		c.Check(len(vpsNalus) == 1 && bytes.Equal(vpsNalus[0], fx.vps), "hvcC carries the original VPS bytes (no global renumbering)")
		c.Check(vse.LhvC != nil, "lhvC present because enhancement layers 2 and 7 survive")
		hvSPS := vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_SPS)
		hvPPS := vse.HvcC.DecConfRec.GetNalusForType(hevc.NALU_PPS)
		c.Check(len(hvSPS) == 1 && opLayerOf(hvSPS[0]) == 0, "hvcC SPS is the layer-0 SPS only")
		c.Check(len(hvPPS) == 1 && opLayerOf(hvPPS[0]) == 0, "hvcC PPS is the layer-0 PPS only")
		lhSPS := vse.LhvC.GetNalusForType(hevc.NALU_SPS)
		lhPPS := vse.LhvC.GetNalusForType(hevc.NALU_PPS)
		lhSPSLayerSet := map[byte]bool{}
		lhPPSLayerSet := map[byte]bool{}
		for _, n := range lhSPS {
			lhSPSLayerSet[opLayerOf(n)] = true
		}
		for _, n := range lhPPS {
			lhPPSLayerSet[opLayerOf(n)] = true
		}
		c.Check(reflect.DeepEqual(sortedIDs(lhSPSLayerSet), []byte{2, 7}),
			"lhvC SPS layers %v, want [2 7]", sortedIDs(lhSPSLayerSet))
		c.Check(reflect.DeepEqual(sortedIDs(lhPPSLayerSet), []byte{2, 7}),
			"lhvC PPS layers %v, want [2 7]", sortedIDs(lhPPSLayerSet))
		c.Check(len(lhSPS) == 2 && len(lhPPS) == 2, "lhvC carries exactly two enhancement SPS and two PPS (layer 5 removed)")
		for _, n := range append(append([][]byte{}, lhSPS...), lhPPS...) {
			L := opLayerOf(n)
			c.Check(L == 2 || L == 7, "lhvC parameter set layer %d belongs to retained set {2,7}", L)
		}

		// --- oinf/linf boxes in the output MP4 match the planned projection. ---
		oinf, linf := opReadGroups(t, outPath)
		c.Check(oinf != nil && linf != nil, "output MP4 carries oinf and linf sample groups")
		if oinf != nil {
			c.Check(len(oinf.OperatingPoints) == 1, "oinf lists exactly the selected OLS")
			c.Check(int(oinf.OperatingPoints[0].OutputLayerSetIdx) == 2, "oinf OP source numbering is 2")
			op := oinf.OperatingPoints[0]
			c.Check(len(op.Layers) == 3, "oinf OP lists 3 retained layers")
			for _, l := range op.Layers {
				c.Check(l.LayerID == 0 || l.LayerID == 2 || l.LayerID == 7, "oinf layer %d in retained set", l.LayerID)
				c.Check(int(l.PtlIdx) < len(oinf.ProfileTierLevels), "oinf PtlIdx %d resolves in carried PTL table", l.PtlIdx)
			}
			outFlags := map[byte]bool{}
			for _, l := range op.Layers {
				if l.IsOutputLayer {
					outFlags[l.LayerID] = true
				}
			}
			c.Check(len(outFlags) == 1 && outFlags[7], "only display layer 7 is marked output; decoding deps 0/2 are not output")
			c.Check(len(oinf.DependencyLayers) == 3, "oinf dependency layers = 3")
		}
		if linf != nil {
			c.Check(len(linf.Layers) == 3, "linf lists exactly 3 retained layers")
			for _, l := range linf.Layers {
				c.Check(l.LayerID == 0 || l.LayerID == 2 || l.LayerID == 7, "linf layer %d retained", l.LayerID)
			}
		}

		// --- Parameter errors: invalid OLS number, no partial file. ---
		badOut := filepath.Join(fx.dir, "bad-ols.mp4")
		_, err = opRunAdd(t, "-fps", "30", "-ols", "9", fx.path, badOut)
		c.Check(err != nil && strings.Contains(err.Error(), "out of range"), "OLS 9 rejected: %v", err)
		if _, statErr := os.Stat(badOut); !os.IsNotExist(statErr) {
			c.Check(false, "no output file may be created for a rejected OLS (stat err=%v)", statErr)
		}
		negOut := filepath.Join(fx.dir, "neg-ols.mp4")
		_, err = opRunAdd(t, "-fps", "30", "-ols", "-1", fx.path, negOut)
		c.Check(err != nil && strings.Contains(err.Error(), "non-negative"), "negative -ols rejected: %v", err)
		if _, statErr := os.Stat(negOut); !os.IsNotExist(statErr) {
			c.Check(false, "no output file for negative -ols")
		}

		// --- Missing required layer in an AU is rejected. ---
		missLayer := writeOpFixture(t, opFixtureOpts{missingVCLInAU: map[int]byte{1: 7}})
		missOut := filepath.Join(missLayer.dir, "miss-layer.mp4")
		_, err = opRunAdd(t, "-fps", "30", "-ols", "2", missLayer.path, missOut)
		c.Check(err != nil && strings.Contains(err.Error(), "missing a picture for required layer 7"),
			"AU missing layer 7 rejected: %v", err)
		if _, statErr := os.Stat(missOut); !os.IsNotExist(statErr) {
			c.Check(false, "no partial output for missing-layer stream")
		}

		// --- Missing parameter set for a retained layer is rejected. ---
		noPS := writeOpFixture(t, opFixtureOpts{omitPS: map[byte]bool{2: true}})
		psOut := filepath.Join(noPS.dir, "no-ps.mp4")
		_, err = opRunAdd(t, "-fps", "30", "-ols", "2", noPS.path, psOut)
		c.Check(err != nil && strings.Contains(err.Error(), "missing SPS parameter set for retained layer 2"),
			"missing layer-2 SPS rejected: %v", err)
		if _, statErr := os.Stat(psOut); !os.IsNotExist(statErr) {
			c.Check(false, "no partial output for missing parameter set")
		}

		// --- Default mode (no -ols): all layers and all source OLSs remain. ---
		defOut := filepath.Join(fx.dir, "default.mp4")
		log, err = opRunAdd(t, "-fps", "30", fx.path, defOut)
		c.Check(err == nil, "default add (no -ols): %v\n%s", err, log)
		if err == nil {
			defSamples := opReadSamples(t, defOut)
			c.Check(len(defSamples) == 3, "default mode keeps 3 AUs")
			defCounts := opCountLayers(opFlatten(defSamples))
			c.Check(defCounts[0] > 0 && defCounts[2] > 0 && defCounts[5] > 0 && defCounts[7] > 0,
				"default mode keeps every layer incl. side branch 5: %v", defCounts)
			defVSE := opReadVSE(t, defOut)
			c.Check(defVSE.LhvC != nil, "default mode keeps lhvC")
			defOinf, defLinf := opReadGroups(t, defOut)
			c.Check(defOinf != nil && len(defOinf.OperatingPoints) == 4,
				"default oinf lists all 4 source OLSs, got %d", func() int {
					if defOinf != nil {
						return len(defOinf.OperatingPoints)
					}
					return -1
				}())
			c.Check(defLinf != nil && len(defLinf.Layers) == 4, "default linf lists all 4 layers")
			// The default builder now follows the retained OLS->LS mapping:
			// OLS 2 (source number 2) must still describe {0,2,7}.
			if defOinf != nil && len(defOinf.OperatingPoints) == 4 {
				op2 := defOinf.OperatingPoints[2]
				var ids []byte
				for _, l := range op2.Layers {
					ids = append(ids, l.LayerID)
				}
				c.Check(reflect.DeepEqual(ids, []byte{0, 2, 7}), "default oinf OLS2 layers %v, want [0 2 7]", ids)
				var outs []byte
				for _, l := range op2.Layers {
					outs = append(outs, b2b(l.IsOutputLayer))
				}
				c.Check(reflect.DeepEqual(outs, []byte{0, 0, 1}), "default oinf OLS2 output flags %v, want [0 0 1]", outs)
			}
		}
	})
}

// TestOperatingPointRoundTrip checks the MP4 -> smaller-OLS path against the
// direct Annex B -> same OLS path (payload bytes and timing), the all-layer
// -ols encapsulation, and the real Apple stereo MP4 base/stereo selections.
func TestOperatingPointRoundTrip(t *testing.T) {
	fx := writeOpFixture(t, opFixtureOpts{})
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Stage 1: encapsulate the rich stream with the OLS that contains all
		// layers (source OLS 1, whose output flags are all true).
		allPath := filepath.Join(fx.dir, "all-ols1.mp4")
		log, err := opRunAdd(t, "-fps", "30", "-ols", "1", fx.path, allPath)
		c.Check(err == nil, "stage1 annexB -ols 1: %v\n%s", err, log)
		if err != nil {
			return
		}
		allSamples := opReadSamples(t, allPath)
		c.Check(len(allSamples) == 3, "all-layer OLS mux keeps 3 AUs")
		for au, s := range allSamples {
			layers := opSampleLayerSet(s)
			for _, L := range opFixtureLayers {
				c.Check(layers[L] && opHasVCL(s, L), "all-ols1 AU %d contains layer %d pictures", au, L)
			}
		}
		allVSE := opReadVSE(t, allPath)
		c.Check(allVSE.LhvC != nil, "all-ols1 output has lhvC")
		allOinf, allLinf := opReadGroups(t, allPath)
		c.Check(allOinf != nil && len(allOinf.OperatingPoints) == 1, "all-ols1 oinf has one OP")
		if allOinf != nil {
			c.Check(int(allOinf.OperatingPoints[0].OutputLayerSetIdx) == 1, "all-ols1 oinf OP keeps source index 1")
			c.Check(len(allOinf.OperatingPoints[0].Layers) == 4, "all-ols1 OP lists 4 layers")
		}
		c.Check(allLinf != nil && len(allLinf.Layers) == 4, "all-ols1 linf lists 4 layers")

		// Stage 2a: select the smaller OLS 2 from the MP4 produced in stage 1.
		smallFromMp4 := filepath.Join(fx.dir, "small-from-mp4.mp4")
		log, err = opRunAdd(t, "-ols", "2", allPath, smallFromMp4)
		c.Check(err == nil, "stage2 mp4 -ols 2: %v\n%s", err, log)
		if err != nil {
			return
		}

		// Stage 2b: select the same OLS 2 directly from the Annex B stream.
		smallDirect := filepath.Join(fx.dir, "small-direct.mp4")
		log, err = opRunAdd(t, "-fps", "30", "-ols", "2", fx.path, smallDirect)
		c.Check(err == nil, "direct annexB -ols 2: %v\n%s", err, log)
		if err != nil {
			return
		}

		a := opReadSamples(t, smallFromMp4)
		b := opReadSamples(t, smallDirect)
		c.Check(len(a) == len(b) && len(a) == 3, "both small outputs have 3 samples (mp4-path=%d direct-path=%d)", len(a), len(b))
		for i := range a {
			c.Check(len(a[i]) == len(b[i]), "AU %d NAL count matches across paths (%d vs %d)", i, len(a[i]), len(b[i]))
			for j := range a[i] {
				if j < len(b[i]) {
					c.Check(bytes.Equal(a[i][j], b[i][j]), "AU %d NAL %d retained bytes identical across MP4 and Annex B paths", i, j)
				}
			}
			c.Check(bytes.Equal(opConcatSample(a[i]), opConcatSample(b[i])),
				"AU %d projected NAL payload bytes identical between paths", i)
		}

		// Timing tables must match (timescale/duration/sync/ctts).
		tsA, dA, nA, cttsA, syncA := opTiming(t, smallFromMp4)
		tsB, dB, nB, cttsB, syncB := opTiming(t, smallDirect)
		c.Check(tsA == 30000 && tsB == 30000, "timescale 30000 in both outputs (%d,%d)", tsA, tsB)
		c.Check(dA == 1000 && dB == 1000, "fixed sample duration 1000 in both (%d,%d)", dA, dB)
		c.Check(nA == 3 && nB == 3, "sample count 3 in timing tables")
		c.Check(reflect.DeepEqual(cttsA, cttsB), "composition offsets match (%v vs %v)", cttsA, cttsB)
		c.Check(reflect.DeepEqual(syncA, syncB) && reflect.DeepEqual(syncA, []uint32{1}),
			"sync sample positions preserved as [1], got mp4=%v direct=%v", syncA, syncB)

		// Descriptors must match too: decoded oinf/linf and the original VPS.
		oa, la := opReadGroups(t, smallFromMp4)
		ob, lb := opReadGroups(t, smallDirect)
		c.Check(reflect.DeepEqual(oa, ob), "projected oinf identical across the two input paths")
		c.Check(reflect.DeepEqual(la, lb), "projected linf identical across the two input paths")
		va := opReadVSE(t, smallFromMp4)
		vb := opReadVSE(t, smallDirect)
		vpsA := va.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)
		vpsB := vb.HvcC.DecConfRec.GetNalusForType(hevc.NALU_VPS)
		c.Check(len(vpsA) == 1 && bytes.Equal(vpsA[0], fx.vps), "MP4-path output keeps source VPS bytes")
		c.Check(len(vpsB) == 1 && bytes.Equal(vpsB[0], fx.vps), "Annex-B-path output keeps source VPS bytes")
		c.Check(va.Width == 160 && va.Height == 120 && vb.Width == 160 && vb.Height == 120,
			"picture dimensions 160x120 preserved")

		// --- Real Apple MV-HEVC file: base OLS 0 strips enhancement + spatial
		// markers; stereo OLS 1 keeps everything and the markers. ---
		appleSrc := "testdata/stereo_spatial.mp4"
		srcSamples := opReadSamples(t, appleSrc)
		_, _, srcNR, srcCtts, srcSync := opTiming(t, appleSrc)
		c.Check(srcNR == 10, "Apple source has 10 samples")

		appleBase := filepath.Join(fx.dir, "apple-ols0.mp4")
		log, err = opRunAdd(t, "-ols", "0", appleSrc, appleBase)
		c.Check(err == nil, "Apple file -ols 0: %v\n%s", err, log)
		if err == nil {
			abVSE := opReadVSE(t, appleBase)
			c.Check(abVSE.LhvC == nil, "base-only selection removes lhvC")
			c.Check(abVSE.Vexu == nil, "single-view selection removes binocular vexu/stri/hero markers")
			c.Check(abVSE.Hfov == nil, "single-view selection removes hfov")
			abOinf, abLinf := opReadGroups(t, appleBase)
			c.Check(abOinf != nil && len(abOinf.OperatingPoints) == 1, "apple base oinf has one OP")
			if abOinf != nil {
				op0 := abOinf.OperatingPoints[0]
				c.Check(int(op0.OutputLayerSetIdx) == 0, "apple base OP keeps source OLS number 0")
				c.Check(len(op0.Layers) == 1 && op0.Layers[0].LayerID == 0 && op0.Layers[0].IsOutputLayer,
					"apple base OP lists only output layer 0, got %+v", op0.Layers)
			}
			c.Check(abLinf != nil && len(abLinf.Layers) == 1 && abLinf.Layers[0].LayerID == 0,
				"apple base linf lists only layer 0")
			abSamples := opReadSamples(t, appleBase)
			c.Check(len(abSamples) == 10, "apple base output keeps 10 AUs")
			for i := range srcSamples {
				var want [][]byte
				for _, n := range srcSamples[i] {
					if opLayerOf(n) == 0 {
						want = append(want, n)
					}
				}
				c.Check(reflect.DeepEqual(abSamples[i], want),
					"apple base AU %d payload equals source layer-0 NALs in order", i+1)
			}
			_, _, abNR, abCtts, abSync := opTiming(t, appleBase)
			c.Check(abNR == 10, "apple base timing sample count 10")
			c.Check(reflect.DeepEqual(abCtts, srcCtts), "apple base ctts composition offsets preserved")
			c.Check(reflect.DeepEqual(abSync, srcSync) && reflect.DeepEqual(abSync, []uint32{1}),
				"apple base sync positions preserved [1], got %v", abSync)
			ts, d, _, _, _ := opTiming(t, appleBase)
			c.Check(ts == 600 && d == 20, "apple base timescale/duration 600/20 preserved, got %d/%d", ts, d)
		}

		appleStereo := filepath.Join(fx.dir, "apple-ols1.mp4")
		log, err = opRunAdd(t, "-ols", "1", appleSrc, appleStereo)
		c.Check(err == nil, "Apple file -ols 1: %v\n%s", err, log)
		if err == nil {
			asVSE := opReadVSE(t, appleStereo)
			c.Check(asVSE.LhvC != nil, "stereo OLS keeps lhvC")
			c.Check(asVSE.Vexu != nil && asVSE.Vexu.Eyes != nil && asVSE.Vexu.Eyes.Stri != nil,
				"multi-view selection keeps vexu/stri markers")
			if asVSE.Vexu != nil && asVSE.Vexu.Eyes != nil && asVSE.Vexu.Eyes.Stri != nil {
				c.Check(asVSE.Vexu.Eyes.Stri.HasLeftEye() && asVSE.Vexu.Eyes.Stri.HasRightEye(),
					"stri still claims left and right eyes")
			}
			if asVSE.Vexu != nil && asVSE.Vexu.Eyes != nil && asVSE.Vexu.Eyes.Hero != nil {
				c.Check(asVSE.Vexu.Eyes.Hero.HeroEye == 1, "hero eye remains left (1), got %d", asVSE.Vexu.Eyes.Hero.HeroEye)
			}
			c.Check(asVSE.Hfov != nil, "multi-view selection keeps hfov")
			asOinf, _ := opReadGroups(t, appleStereo)
			c.Check(asOinf != nil && len(asOinf.OperatingPoints) == 1, "apple stereo oinf has one OP")
			if asOinf != nil {
				op1 := asOinf.OperatingPoints[0]
				c.Check(int(op1.OutputLayerSetIdx) == 1, "apple stereo OP keeps source OLS number 1")
				c.Check(len(op1.Layers) == 2, "apple stereo OP lists both layers")
				var outs []bool
				for _, l := range op1.Layers {
					outs = append(outs, l.IsOutputLayer)
					c.Check(l.LayerID == 0 || l.LayerID == 1, "apple stereo layer id %d", l.LayerID)
				}
				c.Check(outs[0] && outs[1], "both stereo layers remain output")
			}
			asSamples := opReadSamples(t, appleStereo)
			c.Check(len(asSamples) == len(srcSamples), "apple stereo keeps 10 AUs")
			for i := range srcSamples {
				c.Check(reflect.DeepEqual(asSamples[i], srcSamples[i]),
					"apple -ols 1 AU %d payload is identity (all layers retained)", i+1)
			}
		}
	})
}

// Example demonstrates Go-generated multilayer material and the per-layer NAL
// counts before/after selecting source OLS 2 (display layer 7, closure
// {0,2,7}; the unrelated layer-5 branch is projected away).
func Example() {
	dir, err := os.MkdirTemp("", "mp4ff-ols-example-")
	if err != nil {
		panic(err)
	}
	defer os.RemoveAll(dir)
	fx, err := buildOpFixture(dir, opFixtureOpts{})
	if err != nil {
		panic(err)
	}
	vps, err := hevc.ParseVPSNALUnit(fx.vps)
	if err != nil {
		panic(err)
	}
	sel, err := planOperatingPoint(vps, 2)
	if err != nil {
		panic(err)
	}
	before := map[byte]int{}
	after := map[byte]int{}
	for _, au := range fx.aus {
		for _, n := range au {
			L := opLayerOf(n)
			before[L]++
			if sel.retainedIDs[L] {
				after[L]++
			}
		}
	}
	fmt.Println("per-layer AU NAL counts before -ols 2 (source OLS 2: display layer 7, closure 0+2+7):")
	for _, L := range opFixtureLayers {
		fmt.Printf("  nuh_layer_id %d: %d NALs\n", L, before[L])
	}
	fmt.Println("per-layer AU NAL counts after -ols 2:")
	for _, L := range opFixtureLayers {
		fmt.Printf("  nuh_layer_id %d: %d NALs\n", L, after[L])
	}
	// Output:
	// per-layer AU NAL counts before -ols 2 (source OLS 2: display layer 7, closure 0+2+7):
	//   nuh_layer_id 0: 13 NALs
	//   nuh_layer_id 2: 7 NALs
	//   nuh_layer_id 5: 6 NALs
	//   nuh_layer_id 7: 8 NALs
	// per-layer AU NAL counts after -ols 2:
	//   nuh_layer_id 0: 13 NALs
	//   nuh_layer_id 2: 7 NALs
	//   nuh_layer_id 5: 0 NALs
	//   nuh_layer_id 7: 8 NALs
}
