package opproject

import (
	"bytes"
	"encoding/binary"
	"fmt"

	"github.com/Eyevinn/mp4ff/hevc"
)

// TaggedNal is one NAL unit with its parsed header information. Data keeps
// the exact NAL unit bytes (including the 2-byte NAL header and any emulation
// prevention bytes) from the source.
type TaggedNal struct {
	Data    []byte
	LayerID byte
	Type    hevc.NaluType
}

// ConfigNalus holds deduplicated parameter-set NAL units extracted from an
// Annex B stream, bucketed by nuh_layer_id.
type ConfigNalus struct {
	VPS [][]byte
	SPS map[byte][][]byte
	PPS map[byte][][]byte
}

func newConfigNalus() ConfigNalus {
	return ConfigNalus{SPS: map[byte][][]byte{}, PPS: map[byte][][]byte{}}
}

func appendUniqueNalu(dst [][]byte, nalu []byte) [][]byte {
	key := string(nalu)
	for _, n := range dst {
		if string(n) == key {
			return dst
		}
	}
	return append(dst, nalu)
}

// AccessUnit is one grouped access unit: the NAL units that belong together
// (in source order), with parameter sets already removed into ConfigNalus.
type AccessUnit struct {
	Nalus []TaggedNal
}

// GroupAnnexBAUs splits extracted Annex B NAL units into parameter sets and
// access units using the AU/SEI boundary rules required for OLS projection:
//
//   - VPS/SPS/PPS are moved to ConfigNalus (and later projected by layer);
//   - an AUD starts a new access unit;
//   - EOS/EOB flush the current AU and act as sequence/stream boundaries;
//   - a base-layer (layer 0) prefix SEI that follows an already started base
//     picture begins the next AU group (a "new AU prefix");
//   - enhancement-layer prefix SEI stays with the immediately following
//     same-layer picture in the current AU;
//   - suffix SEI belongs to the AU that has already started;
//   - a base-layer first-slice VCL NAL starts a new AU when the current group
//     already contains a base picture (fallback boundary for streams without
//     AUD / preceding base prefix SEI).
//
// NAL bytes and relative order inside an AU are preserved.
func GroupAnnexBAUs(allNalus [][]byte) (ConfigNalus, []AccessUnit, error) {
	cfg := newConfigNalus()
	var aus []AccessUnit
	var cur []TaggedNal

	flush := func() {
		if len(cur) > 0 {
			aus = append(aus, AccessUnit{Nalus: cur})
			cur = nil
		}
	}
	auHasBaseVCL := func() bool {
		for _, tn := range cur {
			if tn.LayerID == 0 && tn.Type <= 31 {
				return true
			}
		}
		return false
	}

	for _, nalu := range allNalus {
		if len(nalu) < 2 {
			continue
		}
		info := hevc.ParseNaluHeader(nalu)
		tn := TaggedNal{Data: nalu, LayerID: info.LayerID, Type: info.Type}
		switch info.Type {
		case hevc.NALU_VPS:
			cfg.VPS = appendUniqueNalu(cfg.VPS, nalu)
		case hevc.NALU_SPS:
			cfg.SPS[info.LayerID] = appendUniqueNalu(cfg.SPS[info.LayerID], nalu)
		case hevc.NALU_PPS:
			cfg.PPS[info.LayerID] = appendUniqueNalu(cfg.PPS[info.LayerID], nalu)
		case hevc.NALU_AUD:
			flush()
			cur = append(cur, tn)
		case hevc.NALU_EOS, hevc.NALU_EOB:
			// Sequence/bitstream boundary: close the current AU so that no
			// SEI is carried across the boundary. Marker NALs themselves are
			// not part of an MP4 sample.
			flush()
		case hevc.NALU_SEI_PREFIX:
			if info.LayerID == 0 && auHasBaseVCL() {
				flush()
			}
			cur = append(cur, tn)
		case hevc.NALU_SEI_SUFFIX:
			cur = append(cur, tn)
		default:
			if info.Type <= 31 { // VCL slice NAL
				firstSlice := nalu[2]&0x80 != 0 // first_slice_segment_in_pic_flag
				if info.LayerID == 0 && firstSlice && auHasBaseVCL() {
					flush()
				}
			}
			cur = append(cur, tn)
		}
	}
	flush()
	return cfg, aus, nil
}

// SerializeAU serializes an AU to length-prefixed NAL units (4-byte lengths),
// keeping only NALs whose layer is in keep. The NAL bytes and their order are
// preserved; multi-slice and enhancement NALs remain separate NAL units and
// never become extra samples.
func SerializeAU(au AccessUnit, keep map[byte]bool) ([]byte, uint32) {
	var buf bytes.Buffer
	var size uint32
	for _, tn := range au.Nalus {
		if !keep[tn.LayerID] {
			continue
		}
		var lenBuf [4]byte
		binary.BigEndian.PutUint32(lenBuf[:], uint32(len(tn.Data)))
		buf.Write(lenBuf[:])
		buf.Write(tn.Data)
		size += 4 + uint32(len(tn.Data))
	}
	return buf.Bytes(), size
}

// FilterSampleNalus rewrites a length-prefixed sample with the given length
// field size (1, 2 or 4 bytes), keeping only NALs whose layer id is in keep.
// Output always uses 4-byte length prefixes. NAL bytes and relative order
// are preserved.
func FilterSampleNalus(sample []byte, lengthSize int, keep map[byte]bool) ([]byte, error) {
	if lengthSize != 1 && lengthSize != 2 && lengthSize != 4 {
		return nil, fmt.Errorf("unsupported NAL length size %d", lengthSize)
	}
	var out bytes.Buffer
	pos := 0
	for pos < len(sample) {
		if pos+lengthSize > len(sample) {
			return nil, fmt.Errorf("truncated NAL length field at byte %d", pos)
		}
		var n int
		switch lengthSize {
		case 1:
			n = int(sample[pos])
		case 2:
			n = int(binary.BigEndian.Uint16(sample[pos : pos+2]))
		case 4:
			n = int(binary.BigEndian.Uint32(sample[pos : pos+4]))
		}
		pos += lengthSize
		if n < 2 || pos+n > len(sample) {
			return nil, fmt.Errorf("invalid NAL length %d at byte %d", n, pos-lengthSize)
		}
		nalu := sample[pos : pos+n]
		info := hevc.ParseNaluHeader(nalu)
		if keep[info.LayerID] {
			var lenBuf [4]byte
			binary.BigEndian.PutUint32(lenBuf[:], uint32(n))
			out.Write(lenBuf[:])
			out.Write(nalu)
		}
		pos += n
	}
	return out.Bytes(), nil
}

// SampleLayerCounts returns the number of NAL units of each nuh_layer_id in a
// length-prefixed sample and the ordered list of (type, layer) pairs.
func SampleNalus(sample []byte, lengthSize int) ([]TaggedNal, error) {
	var nalus []TaggedNal
	pos := 0
	for pos < len(sample) {
		if pos+lengthSize > len(sample) {
			return nil, fmt.Errorf("truncated NAL length field at byte %d", pos)
		}
		var n int
		switch lengthSize {
		case 1:
			n = int(sample[pos])
		case 2:
			n = int(binary.BigEndian.Uint16(sample[pos : pos+2]))
		case 4:
			n = int(binary.BigEndian.Uint32(sample[pos : pos+4]))
		default:
			return nil, fmt.Errorf("unsupported NAL length size %d", lengthSize)
		}
		pos += lengthSize
		if n < 2 || pos+n > len(sample) {
			return nil, fmt.Errorf("invalid NAL length %d at byte %d", n, pos-lengthSize)
		}
		nalu := sample[pos : pos+n]
		info := hevc.ParseNaluHeader(nalu)
		nalus = append(nalus, TaggedNal{Data: nalu, LayerID: info.LayerID, Type: info.Type})
		pos += n
	}
	return nalus, nil
}

// ValidateAULayers checks that every retained (required) layer has at least
// one VCL NAL in every access unit. A missing required layer in an AU is a
// hard error: producing a projected file that claims an operating point the
// bitstream cannot decode is not acceptable.
func ValidateAULayers(aus []AccessUnit, keep map[byte]bool) error {
	required := make([]byte, 0, len(keep))
	for lid := range keep {
		required = append(required, lid)
	}
	for ai, au := range aus {
		hasVCL := make(map[byte]bool)
		for _, tn := range au.Nalus {
			if tn.Type <= 31 {
				hasVCL[tn.LayerID] = true
			}
		}
		for _, lid := range required {
			if !hasVCL[lid] {
				return fmt.Errorf("access unit %d is missing a VCL NAL for required layer %d", ai+1, lid)
			}
		}
	}
	return nil
}

// ValidateSampleLayers is the MP4-sample counterpart of ValidateAULayers.
func ValidateSampleLayers(sample []byte, lengthSize int, keep map[byte]bool, sampleNr int) error {
	nalus, err := SampleNalus(sample, lengthSize)
	if err != nil {
		return fmt.Errorf("sample %d: %w", sampleNr, err)
	}
	hasVCL := make(map[byte]bool)
	for _, tn := range nalus {
		if tn.Type <= 31 {
			hasVCL[tn.LayerID] = true
		}
	}
	for lid := range keep {
		if !hasVCL[lid] {
			return fmt.Errorf("sample %d is missing a VCL NAL for required layer %d", sampleNr, lid)
		}
	}
	return nil
}

// IsIRAPSlice reports whether a VCL NAL type is an IRAP (IDR/CRA) picture.
func IsIRAPSlice(t hevc.NaluType) bool {
	switch t {
	case hevc.NALU_IDR_W_RADL, hevc.NALU_IDR_N_LP, hevc.NALU_CRA,
		hevc.NALU_BLA_W_LP, hevc.NALU_BLA_W_RADL, hevc.NALU_BLA_N_LP:
		return true
	}
	return false
}
