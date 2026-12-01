package main

import (
	"encoding/binary"
	"fmt"
	"sort"

	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
)

// naluLengthSize is the only length-prefix size this muxer writes or accepts
// when re-muxing MP4 input (LengthSizeMinusOne == 3).
const naluLengthSize = 4

// sampleNaluInfo records the outcome of walking one length-prefixed sample.
type sampleNaluInfo struct {
	nalCountPerLayer map[byte]int
	maxTemporalID    map[byte]byte
	vclLayers        map[byte]bool
}

// filterLengthPrefixedSample returns a copy of sample with every NAL unit whose
// nuh_layer_id is not in keep removed. Surviving NAL units keep their original
// bytes and relative order; only the 4-byte length prefixes are re-emitted.
func filterLengthPrefixedSample(sample []byte, keep map[byte]bool) ([]byte, sampleNaluInfo, error) {
	info := sampleNaluInfo{
		nalCountPerLayer: make(map[byte]int),
		maxTemporalID:    make(map[byte]byte),
		vclLayers:        make(map[byte]bool),
	}
	var out []byte
	pos := 0
	for pos < len(sample) {
		if pos+naluLengthSize > len(sample) {
			return nil, info, fmt.Errorf("truncated NAL unit length field at byte %d", pos)
		}
		naluLen := int(binary.BigEndian.Uint32(sample[pos : pos+naluLengthSize]))
		nalStart := pos + naluLengthSize
		if naluLen < 2 || nalStart+naluLen > len(sample) {
			return nil, info, fmt.Errorf("NAL unit length %d at byte %d extends past the sample (%d bytes)",
				naluLen, pos, len(sample))
		}
		nalu := sample[nalStart : nalStart+naluLen]
		hdr := hevc.ParseNaluHeader(nalu)
		if keep[hdr.LayerID] {
			lenBuf := make([]byte, naluLengthSize)
			binary.BigEndian.PutUint32(lenBuf, uint32(naluLen))
			out = append(out, lenBuf...)
			out = append(out, nalu...)
			info.nalCountPerLayer[hdr.LayerID]++
			if tid := hdr.TemporalID; tid > info.maxTemporalID[hdr.LayerID] {
				info.maxTemporalID[hdr.LayerID] = tid
			}
			if hevc.IsVideoNaluType(hdr.Type) {
				info.vclLayers[hdr.LayerID] = true
			}
		}
		pos = nalStart + naluLen
	}
	return out, info, nil
}

// filterConfigNalus keeps only parameter-set/SEI NAL units of retained layers.
// VPS NAL units always carry nuh_layer_id 0 and are kept exactly when layer 0
// is retained; every other array type is filtered by its NAL header layer id.
func filterConfigNalus(nalus [][]byte, keep map[byte]bool) [][]byte {
	out := make([][]byte, 0, len(nalus))
	for _, nalu := range nalus {
		if len(nalu) < 2 {
			continue
		}
		if keep[hevc.GetNaluLayerID(nalu[:2])] {
			out = append(out, nalu)
		}
	}
	return out
}

// projectOperatingPoint restricts the parsed input to the given source-VPS
// operating point. Payload (samples) and description (parameter sets, sample
// groups) are projected together so the output never references a layer whose
// NAL units have been removed, and never keeps NAL units of an unrelated layer.
func projectOperatingPoint(inp *mvhevcInput, olsIdx int) error {
	if inp.vps == nil || !inp.vps.IsMultiLayer() {
		return fmt.Errorf("-ols requires a multilayer VPS with a vps_extension")
	}
	op, err := inp.vps.GetOperatingPoint(olsIdx)
	if err != nil {
		return err
	}
	return applyOperatingPoint(inp, op)
}

// applyOperatingPoint projects payload and description onto a resolved
// operating point. It is split from projectOperatingPoint so the base-layer
// guard can be exercised with a synthetic operating point.
func applyOperatingPoint(inp *mvhevcInput, op *hevc.OperatingPoint) error {
	olsIdx := op.OLSIdx
	necessary := op.NecessaryLayerIDs()
	keep := make(map[byte]bool, len(necessary))
	for _, id := range necessary {
		keep[id] = true
	}
	if !keep[0] {
		return fmt.Errorf("operating point %d does not include base layer (nuh_layer_id 0); "+
			"operating points without the base layer are not supported", olsIdx)
	}

	// Every retained layer must have its parameter sets available; the VPS is
	// global and lives on layer 0. Check before touching the samples so a failure
	// never leaves a half-projected input.
	haveSPS := make(map[byte]bool)
	havePPS := make(map[byte]bool)
	for _, list := range [][][]byte{inp.baseSPS, inp.enhSPS} {
		for _, nalu := range list {
			if len(nalu) >= 2 {
				haveSPS[hevc.GetNaluLayerID(nalu[:2])] = true
			}
		}
	}
	for _, list := range [][][]byte{inp.basePPS, inp.enhPPS} {
		for _, nalu := range list {
			if len(nalu) >= 2 {
				havePPS[hevc.GetNaluLayerID(nalu[:2])] = true
			}
		}
	}
	for _, id := range necessary {
		if id == 0 {
			if len(inp.baseVPS) == 0 {
				return fmt.Errorf("missing VPS required by operating point %d", olsIdx)
			}
		} else if _, ok := haveSPS[id]; !ok {
			return fmt.Errorf("missing SPS for retained nuh_layer_id %d required by operating point %d",
				id, olsIdx)
		}
		if _, ok := havePPS[id]; !ok {
			return fmt.Errorf("missing PPS for retained nuh_layer_id %d required by operating point %d",
				id, olsIdx)
		}
	}

	// Project every access unit, preserving AU count, sync positions and the
	// bytes/order of the surviving NAL units.
	maxTemporalID := make(map[byte]byte)
	for i := range inp.samples {
		filtered, info, err := filterLengthPrefixedSample(inp.samples[i].data, keep)
		if err != nil {
			return fmt.Errorf("access unit %d: %w", i+1, err)
		}
		if len(filtered) == 0 {
			return fmt.Errorf("access unit %d has no NAL units after selecting operating point %d",
				i+1, olsIdx)
		}
		for _, id := range necessary {
			if !info.vclLayers[id] {
				return fmt.Errorf("access unit %d is missing required nuh_layer_id %d of operating point %d",
					i+1, id, olsIdx)
			}
		}
		for id, tid := range info.maxTemporalID {
			if tid > maxTemporalID[id] {
				maxTemporalID[id] = tid
			}
		}
		inp.samples[i].data = filtered
		inp.samples[i].size = uint32(len(filtered))
	}

	// Project the decoder configuration records, keeping dependency-layer sets.
	inp.baseVPS = filterConfigNalus(inp.baseVPS, keep)
	inp.baseSPS = filterConfigNalus(inp.baseSPS, keep)
	inp.basePPS = filterConfigNalus(inp.basePPS, keep)
	inp.baseSEI = filterConfigNalus(inp.baseSEI, keep)
	inp.enhSPS = filterConfigNalus(inp.enhSPS, keep)
	inp.enhPPS = filterConfigNalus(inp.enhPPS, keep)

	// Build the projected oinf/linf sample group entries.
	oinf, err := mp4.BuildOinfForOperatingPoint(inp.vps, op, maxTemporalID)
	if err != nil {
		return fmt.Errorf("build projected oinf: %w", err)
	}
	linf, err := mp4.BuildLinfForLayerIDs(inp.vps, necessary, maxTemporalID)
	if err != nil {
		return fmt.Errorf("build projected linf: %w", err)
	}
	inp.olsSelection = &olsIdx
	inp.retainedLayers = keep
	inp.oinfEntry = oinf
	inp.linfEntry = linf

	// The number of displayed views counts distinct view_order_index values of
	// the output layers, not the number of necessary decoding layers.
	outputViews := make(map[byte]bool)
	for _, id := range op.OutputLayerIDs() {
		viewIdx, ok := inp.vps.ViewOrderIndexForLayerID(id)
		if !ok {
			viewIdx = id // no view dimension signalled: each layer id is its own view
		}
		outputViews[viewIdx] = true
	}
	inp.outputViewCount = len(outputViews)
	if inp.outputViewCount < 2 {
		// A single-view selection must not keep stereo/hero spatial claims.
		inp.addSpatial = false
	}
	return nil
}

// sortedLayerIDs returns the map keys in ascending order, for stable logs.
func sortedLayerIDs(m map[byte]bool) []byte {
	out := make([]byte, 0, len(m))
	for id := range m {
		out = append(out, id)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}
