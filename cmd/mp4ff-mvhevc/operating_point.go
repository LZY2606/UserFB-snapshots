package main

import (
	"encoding/binary"
	"fmt"

	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
)

// maxSupportedOPCount is the supported upper bound for layers, layer sets and
// output layer sets. The VPS parser already bounds the number of layers to
// hevc.maxLayers (8); OLS selection additionally requires the OLS count to
// fit the same bound. Streams outside this scope are rejected instead of
// producing a partially projected file.
const maxSupportedOPCount = 8

// nalTypeVCLMax is the highest VCL NAL unit type (types 0..31 are slice
// pictures; types 32+ are parameter sets, AUD/EOS/EOB and SEI).
const nalTypeVCLMax = hevc.NaluType(31)

// opSelection is the result of selecting one source VPS operating point.
//
// The four indexes used by the HEVC multilayer syntax are kept separate:
//   - olsIndex      : the OLS number in the source VPS (the -ols argument and
//     the oinf output_layer_set_idx written to the output);
//   - layerSetIndex : the layer-set number the OLS references (may be shared
//     by several OLSs through layer_set_idx_for_ols);
//   - VPS position  : the index into VPS layer arrays (0..MaxLayersMinus1),
//     used by the dependency matrices;
//   - nuh_layer_id  : the 6-bit id in the NAL unit header (the layer identity
//     used in samples, hvcC/lhvC and oinf/linf).
type opSelection struct {
	olsIndex       int
	layerSetIndex  int
	retainedIDs    map[byte]bool // nuh_layer_ids in the necessary-layer closure
	outputIDs      map[byte]bool // nuh_layer_ids flagged as output (display)
	viewCount      int           // distinct view_order_index values of output layers
	hasEnhancement bool          // at least one retained layer with nuh_layer_id != 0

	// oinf/linf describe exactly the selected OLS and the retained layers.
	// They are nil for an implicit single-layer VPS OLS 0 (no multilayer
	// sample groups are written in that case).
	oinf *mp4.OinfSampleGroupEntry
	linf *mp4.LinfSampleGroupEntry
}

// planOperatingPoint derives the retained-layer closure and the projected
// oinf/linf for olsIndex in vps. The closure is computed independently from
// output_layer_flag and the direct dependency graph and is cross-checked
// against the VPS parser's NecessaryLayersFlag semantics.
func planOperatingPoint(vps *hevc.VPS, olsIndex int) (*opSelection, error) {
	if olsIndex < 0 {
		return nil, fmt.Errorf("invalid -ols value %d: must be a non-negative integer", olsIndex)
	}
	if vps == nil {
		return nil, fmt.Errorf("no VPS available for operating point selection")
	}

	// A plain single-layer VPS has no vps_extension and only the implicit
	// OLS 0 (the base layer). Selecting it is an identity projection and no
	// oinf/linf groups are emitted, matching the ordinary single-layer path.
	if vps.Extension == nil || !vps.IsMultiLayer() {
		if olsIndex != 0 {
			return nil, fmt.Errorf("OLS index %d out of range: the VPS is single-layer and only defines OLS 0", olsIndex)
		}
		return &opSelection{
			olsIndex:      0,
			layerSetIndex: 0,
			retainedIDs:   map[byte]bool{0: true},
			outputIDs:     map[byte]bool{0: true},
			viewCount:     1,
		}, nil
	}

	ext := vps.Extension
	numLayers := int(vps.MaxLayersMinus1) + 1
	numLayerSets := int(vps.NumLayerSetsMinus1) + 1
	numOLS := ext.NumOutputLayerSets
	if numLayers > maxSupportedOPCount {
		return nil, fmt.Errorf("VPS has %d layers, exceeds supported maximum %d", numLayers, maxSupportedOPCount)
	}
	if numLayerSets > maxSupportedOPCount {
		return nil, fmt.Errorf("VPS defines %d layer sets, exceeds supported maximum %d", numLayerSets, maxSupportedOPCount)
	}
	if numOLS > maxSupportedOPCount {
		return nil, fmt.Errorf("VPS defines %d output layer sets, exceeds supported maximum %d", numOLS, maxSupportedOPCount)
	}
	if olsIndex >= numOLS {
		return nil, fmt.Errorf("OLS index %d out of range: source VPS defines %d operating point(s) (valid -ols values 0..%d)",
			olsIndex, numOLS, numOLS-1)
	}

	lsIdx := ext.OlsLayerSetIdx[olsIndex]
	if lsIdx < 0 || lsIdx >= maxSupportedOPCount || ext.NumLayersInIdList[lsIdx] <= 0 {
		return nil, fmt.Errorf("OLS %d maps to invalid layer set index %d", olsIndex, lsIdx)
	}
	nInSet := ext.NumLayersInIdList[lsIdx]
	if nInSet > maxSupportedOPCount {
		return nil, fmt.Errorf("layer set %d contains %d layers, exceeds supported maximum %d", lsIdx, nInSet, maxSupportedOPCount)
	}
	setIDs := make([]byte, nInSet)
	copy(setIDs, ext.LayerSetLayerIdList[lsIdx][:nInSet])

	// nuh_layer_id -> VPS layer position for the layers of this layer set.
	setPos := make(map[byte]int, nInSet)
	for _, id := range setIDs {
		vp := int(ext.LayerIdInVps[id])
		if vp < 0 || vp >= numLayers || ext.LayerIdInNuh[vp] != id {
			return nil, fmt.Errorf("VPS layer mapping inconsistent for nuh_layer_id %d", id)
		}
		setPos[id] = vp
	}

	outputFlag := ext.OutputLayerFlag[olsIndex]
	necessaryFlag := ext.NecessaryLayersFlag[olsIndex]

	// Compute the reference closure ourselves: start from every output layer
	// flagged by output_layer_flag and follow DIRECT references to a fixed
	// point. References must stay inside the OLS's layer set; a dependency on
	// a layer outside the set is an illegal OLS definition for this tool.
	retained := make(map[byte]bool)
	outputIDs := make(map[byte]bool)
	var queue []byte
	numOutput := 0
	for k, id := range setIDs {
		if outputFlag[k] {
			numOutput++
			outputIDs[id] = true
			if !retained[id] {
				retained[id] = true
				queue = append(queue, id)
			}
		}
	}
	if numOutput == 0 {
		return nil, fmt.Errorf("OLS %d has no output layer in layer set %d", olsIndex, lsIdx)
	}
	for len(queue) > 0 {
		id := queue[0]
		queue = queue[1:]
		nRefs := int(ext.NumDirectRefLayers[id])
		for j := 0; j < nRefs; j++ {
			ref := ext.IdDirectRefLayers[id][j]
			if _, ok := setPos[ref]; !ok {
				return nil, fmt.Errorf("OLS %d (layer set %d): layer %d depends on layer %d which is not part of the layer set; illegal dependency",
					olsIndex, lsIdx, id, ref)
			}
			if !retained[ref] {
				retained[ref] = true
				queue = append(queue, ref)
			}
		}
	}

	// The task scope only supports operating points whose decoding closure
	// includes the base layer (nuh_layer_id 0).
	if !retained[0] {
		return nil, fmt.Errorf("OLS %d closure does not include base layer 0; operating points without the base layer are not supported", olsIndex)
	}

	// Cross-check the independently computed closure against the VPS's own
	// necessary-layer derivation (NecessaryLayersFlag is indexed by in-set
	// position k). They must describe the same layer set.
	vpsNecessary := make(map[byte]bool)
	for k, id := range setIDs {
		if necessaryFlag[k] {
			vpsNecessary[id] = true
		}
	}
	if !sameLayerSet(retained, vpsNecessary) {
		return nil, fmt.Errorf("OLS %d: reference closure %v disagrees with VPS necessary layers %v",
			olsIndex, sortedIDs(retained), sortedIDs(vpsNecessary))
	}

	// Source PTL table in the same indexing convention as
	// mp4.BuildOinfFromVPS: index 0 is the VPS base PTL, index i>0 is
	// ext_ptl[i-1].
	srcPTLs := make([]mp4.OinfPTL, 0, ext.NumProfileTierLevel)
	for i := 0; i < ext.NumProfileTierLevel; i++ {
		ptl := vps.ProfileTierLevel
		if i > 0 {
			if i-1 >= len(ext.ExtProfileTierLevels) {
				return nil, fmt.Errorf("OLS %d references PTL index %d but VPS only carries %d extension PTL records",
					olsIndex, i, len(ext.ExtProfileTierLevels))
			}
			ptl = ext.ExtProfileTierLevels[i-1]
		}
		srcPTLs = append(srcPTLs, oinfPTLFromHEVC(ptl))
	}

	// Compact the PTL table to only the records referenced by the selected
	// OLS and remap layer PtlIdx values. Source numbering would also be
	// legal, but compaction keeps the output oinf self-contained; every
	// emitted PtlIdx points at a record actually carried by this oinf.
	ptlRemap := make(map[byte]byte)
	outPTLs := make([]mp4.OinfPTL, 0)
	remapPTL := func(srcIdx byte) (byte, error) {
		if int(srcIdx) >= len(srcPTLs) {
			return 0, fmt.Errorf("OLS %d layer references PTL index %d but VPS carries %d PTL records",
				olsIndex, srcIdx, len(srcPTLs))
		}
		if dst, ok := ptlRemap[srcIdx]; ok {
			return dst, nil
		}
		dst := byte(len(outPTLs))
		ptlRemap[srcIdx] = dst
		outPTLs = append(outPTLs, srcPTLs[srcIdx])
		return dst, nil
	}

	opLayers := make([]mp4.OinfOPLayer, 0, len(retained))
	var maxTid byte
	var minW, minH, maxW, maxH uint16
	var maxChroma, maxBitDepth byte
	outputViewIdx := make(map[byte]bool)
	hasEnhancement := false
	for k, id := range setIDs {
		if !retained[id] {
			continue
		}
		vp := setPos[id]
		srcPtlIdx := ext.ProfileTierLevelIdx[olsIndex][k]
		dstPtlIdx, err := remapPTL(srcPtlIdx)
		if err != nil {
			return nil, err
		}
		isOutput := outputFlag[k]
		opLayers = append(opLayers, mp4.OinfOPLayer{
			PtlIdx:        dstPtlIdx,
			LayerID:       id,
			IsOutputLayer: isOutput,
		})
		if id != 0 {
			hasEnhancement = true
		}
		if isOutput {
			outputIDs[id] = true
			outputViewIdx[ext.ViewOrderIndex(vp)] = true
		}
		if t := ext.SubLayersVpsMaxMinus1[vp]; t > maxTid {
			maxTid = t
		}
		fmtIdx := int(ext.RepFormatIdx[vp])
		if fmtIdx >= 0 && fmtIdx < len(ext.RepFormats) {
			rf := ext.RepFormats[fmtIdx]
			if minW == 0 || rf.PicWidthLumaSamples < minW {
				minW = rf.PicWidthLumaSamples
			}
			if minH == 0 || rf.PicHeightLumaSamples < minH {
				minH = rf.PicHeightLumaSamples
			}
			if rf.PicWidthLumaSamples > maxW {
				maxW = rf.PicWidthLumaSamples
			}
			if rf.PicHeightLumaSamples > maxH {
				maxH = rf.PicHeightLumaSamples
			}
			if rf.ChromaFormatIDC > maxChroma {
				maxChroma = rf.ChromaFormatIDC
			}
			bd := rf.BitDepthLuma
			if rf.BitDepthChroma > bd {
				bd = rf.BitDepthChroma
			}
			if bd > maxBitDepth {
				maxBitDepth = bd
			}
		}
	}
	if len(opLayers) == 0 {
		return nil, fmt.Errorf("OLS %d projection produced no layers", olsIndex)
	}

	oinf := &mp4.OinfSampleGroupEntry{
		ScalabilityMask:   vps.ScalabilityMaskBits(),
		ProfileTierLevels: outPTLs,
		OperatingPoints: []mp4.OinfOperatingPoint{{
			// Keep the source OLS numbering in the output metadata.
			OutputLayerSetIdx: uint16(olsIndex),
			MaxTemporalID:     maxTid,
			Layers:            opLayers,
			MinPicWidth:       minW,
			MinPicHeight:      minH,
			MaxPicWidth:       maxW,
			MaxPicHeight:      maxH,
			MaxChromaFormat:   maxChroma,
			MaxBitDepthMinus8: maxBitDepthMinus8(maxBitDepth),
		}},
	}

	// Dependency layers and linf entries are emitted in VPS layer-position
	// order, restricted to the retained set.
	numDims := popcount16(oinf.ScalabilityMask)
	linf := &mp4.LinfSampleGroupEntry{}
	for vp := 0; vp < numLayers; vp++ {
		id := ext.LayerIdInNuh[vp]
		if !retained[id] {
			continue
		}
		dep := mp4.OinfDependencyLayer{LayerID: id}
		for j := 0; j < int(ext.NumDirectRefLayers[id]); j++ {
			ref := ext.IdDirectRefLayers[id][j]
			if retained[ref] {
				dep.DependsOnLayers = append(dep.DependsOnLayers, ref)
			}
		}
		dimIdx := 0
		for bit := 0; bit < 16; bit++ {
			if oinf.ScalabilityMask&(1<<uint(bit)) != 0 {
				if dimIdx < len(ext.DimensionId[vp]) {
					dep.DimensionIds = append(dep.DimensionIds, ext.DimensionId[vp][dimIdx])
				}
				dimIdx++
			}
		}
		for len(dep.DimensionIds) < numDims {
			dep.DimensionIds = append(dep.DimensionIds, 0)
		}
		oinf.DependencyLayers = append(oinf.DependencyLayers, dep)

		maxTidLayer := ext.SubLayersVpsMaxMinus1[vp]
		linf.Layers = append(linf.Layers, mp4.LinfLayerEntry{
			LayerID:               id,
			MinTemporalID:         0,
			MaxTemporalID:         maxTidLayer,
			SubLayerPresenceFlags: subLayerPresenceMask(maxTidLayer),
		})
	}

	return &opSelection{
		olsIndex:       olsIndex,
		layerSetIndex:  lsIdx,
		retainedIDs:    retained,
		outputIDs:      outputIDs,
		viewCount:      len(outputViewIdx),
		hasEnhancement: hasEnhancement,
		oinf:           oinf,
		linf:           linf,
	}, nil
}

// projectInputForOLS projects both the configuration parameter sets and every
// access-unit sample onto the selected layer set. NAL bytes and their relative
// order inside each AU are preserved; only NALs whose nuh_layer_id is not in
// the retained closure are removed. It validates parameter-set and per-AU
// picture completeness so that a bad input fails before any output file is
// written.
func projectInputForOLS(inp *mvhevcInput, sel *opSelection) error {
	if inp == nil || sel == nil {
		return fmt.Errorf("internal error: missing input or selection")
	}

	// Project configuration NAL lists. The VPS list is intentionally left
	// untouched: the VPS is kept as original bytes with its global numbering.
	inp.baseSPS = filterConfigNalusByLayer(inp.baseSPS, sel.retainedIDs)
	inp.basePPS = filterConfigNalusByLayer(inp.basePPS, sel.retainedIDs)
	inp.baseSEI = filterConfigNalusByLayer(inp.baseSEI, sel.retainedIDs)
	inp.enhSPS = filterConfigNalusByLayer(inp.enhSPS, sel.retainedIDs)
	inp.enhPPS = filterConfigNalusByLayer(inp.enhPPS, sel.retainedIDs)

	if err := validateConfigParameterSets(inp, sel); err != nil {
		return err
	}

	lengthSize := inp.nalLengthSize
	if lengthSize != 1 && lengthSize != 2 && lengthSize != 4 {
		lengthSize = 4
	}
	for i := range inp.samples {
		s := &inp.samples[i]
		nalus, err := parseLengthPrefixedNALs(s.data, lengthSize)
		if err != nil {
			return fmt.Errorf("sample %d: %w", i+1, err)
		}
		kept := make([][]byte, 0, len(nalus))
		hasVCL := make(map[byte]bool)
		for _, nalu := range nalus {
			if len(nalu) < 2 {
				return fmt.Errorf("sample %d: NAL unit shorter than 2 bytes", i+1)
			}
			info := hevc.ParseNaluHeader(nalu)
			if !sel.retainedIDs[info.LayerID] {
				continue
			}
			kept = append(kept, nalu)
			if info.Type <= nalTypeVCLMax {
				hasVCL[info.LayerID] = true
			}
		}
		if len(kept) == 0 {
			return fmt.Errorf("access unit %d contains no NAL for the selected OLS %d", i+1, sel.olsIndex)
		}
		// Every retained decoding layer must have at least one VCL (picture)
		// NAL in each access unit. Multi-slice pictures still count once.
		for id := range sel.retainedIDs {
			if !hasVCL[id] {
				return fmt.Errorf("access unit %d is missing a picture for required layer %d (needed by OLS %d)",
					i+1, id, sel.olsIndex)
			}
		}
		var projected []byte
		for _, nalu := range kept {
			lenBuf := make([]byte, 4)
			binary.BigEndian.PutUint32(lenBuf, uint32(len(nalu)))
			projected = append(projected, lenBuf...)
			projected = append(projected, nalu...)
		}
		s.data = projected
		s.size = uint32(len(projected))
		// isSync and composition offset are sample-level properties and are
		// carried over unchanged; the base-layer IRAP slice is always retained
		// because layer 0 is in every supported closure.
	}
	return nil
}

// validateConfigParameterSets checks that every retained layer has its SPS and
// PPS available in the projected hvcC/lhvC configuration lists.
func validateConfigParameterSets(inp *mvhevcInput, sel *opSelection) error {
	hasSPS := make(map[byte]bool)
	hasPPS := make(map[byte]bool)
	for _, list := range [][][]byte{inp.baseSPS, inp.enhSPS} {
		for _, nalu := range list {
			if len(nalu) >= 2 {
				hasSPS[hevc.ParseNaluHeader(nalu).LayerID] = true
			}
		}
	}
	for _, list := range [][][]byte{inp.basePPS, inp.enhPPS} {
		for _, nalu := range list {
			if len(nalu) >= 2 {
				hasPPS[hevc.ParseNaluHeader(nalu).LayerID] = true
			}
		}
	}
	for id := range sel.retainedIDs {
		if !hasSPS[id] {
			return fmt.Errorf("missing SPS parameter set for retained layer %d (OLS %d)", id, sel.olsIndex)
		}
		if !hasPPS[id] {
			return fmt.Errorf("missing PPS parameter set for retained layer %d (OLS %d)", id, sel.olsIndex)
		}
	}
	if len(inp.baseVPS) == 0 {
		return fmt.Errorf("missing VPS parameter set for OLS %d", sel.olsIndex)
	}
	return nil
}

// filterConfigNalusByLayer keeps configuration NALs whose nuh_layer_id is in
// the retained set.
func filterConfigNalusByLayer(nalus [][]byte, retained map[byte]bool) [][]byte {
	out := make([][]byte, 0, len(nalus))
	for _, nalu := range nalus {
		if len(nalu) < 2 {
			continue
		}
		if retained[hevc.ParseNaluHeader(nalu).LayerID] {
			out = append(out, nalu)
		}
	}
	return out
}

// parseLengthPrefixedNALs splits a sample payload into its NAL units using the
// configured length size (1, 2 or 4 bytes). The returned slices alias data.
func parseLengthPrefixedNALs(data []byte, lengthSize int) ([][]byte, error) {
	var nalus [][]byte
	pos := 0
	for pos < len(data) {
		if pos+lengthSize > len(data) {
			return nil, fmt.Errorf("truncated NAL length field at offset %d", pos)
		}
		var naluLen int
		switch lengthSize {
		case 1:
			naluLen = int(data[pos])
		case 2:
			naluLen = int(binary.BigEndian.Uint16(data[pos : pos+2]))
		default:
			naluLen = int(binary.BigEndian.Uint32(data[pos : pos+4]))
		}
		pos += lengthSize
		if naluLen < 2 || pos+naluLen > len(data) {
			return nil, fmt.Errorf("NAL length %d out of bounds at offset %d", naluLen, pos-lengthSize)
		}
		nalus = append(nalus, data[pos:pos+naluLen])
		pos += naluLen
	}
	return nalus, nil
}

// annexBAU is one access unit as segmented from an Annex B byte stream.
type annexBAU struct {
	nalus [][]byte // NAL bytes in original stream order
}

// groupAnnexBAUs segments flat Annex B NAL units into access units following
// the HEVC multilayer ordering rules used by this tool:
//
//   - AUD starts a new AU and is carried with that AU;
//   - a base-layer (nuh_layer_id 0) prefix SEI starts the next AU group, so a
//     picture prefix is never left in the previous AU; an AUD-only group is
//     coalesced with the following base prefix of the same AU;
//   - an enhancement-layer prefix SEI stays in the current group and belongs
//     to the immediately following same-layer picture (order is preserved);
//   - suffix SEI always belongs to the already started current AU;
//   - a base-layer first-slice segment starts a new AU when the current group
//     already contains a base picture (fallback for streams without AUD/prefix);
//   - EOS/EOB are sequence/bitstream boundaries: the current AU is flushed and
//     the terminator NALs are not carried into samples.
//
// VPS/SPS/PPS NALs are expected to have been removed from nalus and routed to
// the decoder configuration before calling this function.
func groupAnnexBAUs(nalus [][]byte) []annexBAU {
	var aus []annexBAU
	var cur [][]byte

	curHasBaseVCL := func() bool {
		for _, n := range cur {
			if len(n) < 2 {
				continue
			}
			h := hevc.ParseNaluHeader(n)
			if h.LayerID == 0 && h.Type <= nalTypeVCLMax {
				return true
			}
		}
		return false
	}
	curHasBodyBeyondAUD := func() bool {
		for _, n := range cur {
			if len(n) < 2 {
				continue
			}
			if hevc.ParseNaluHeader(n).Type != hevc.NALU_AUD {
				return true
			}
		}
		return false
	}
	flush := func() {
		if len(cur) > 0 {
			aus = append(aus, annexBAU{nalus: cur})
			cur = nil
		}
	}

	for _, n := range nalus {
		if len(n) < 2 {
			continue
		}
		h := hevc.ParseNaluHeader(n)
		switch h.Type {
		case hevc.NALU_AUD:
			flush()
			cur = append(cur, n)
		case hevc.NALU_EOS, hevc.NALU_EOB:
			// Sequence/bitstream boundary; do not carry the terminator.
			flush()
		case hevc.NALU_SEI_PREFIX:
			if h.LayerID == 0 && curHasBodyBeyondAUD() {
				// A new base-layer AU prefix begins the next group.
				flush()
			}
			cur = append(cur, n)
		case hevc.NALU_SEI_SUFFIX:
			// Suffix SEI belongs to the AU that has already started.
			cur = append(cur, n)
		default:
			// VCL slices and any other AU-carried NALs.
			if h.Type <= nalTypeVCLMax && h.LayerID == 0 &&
				len(n) > 2 && n[2]&0x80 != 0 && curHasBaseVCL() {
				// First slice of a new base picture without an explicit
				// AUD/base-prefix boundary.
				flush()
			}
			cur = append(cur, n)
		}
	}
	flush()
	return aus
}

func oinfPTLFromHEVC(ptl hevc.ProfileTierLevel) mp4.OinfPTL {
	return mp4.OinfPTL{
		GeneralProfileSpace:              ptl.GeneralProfileSpace,
		GeneralTierFlag:                  ptl.GeneralTierFlag,
		GeneralProfileIDC:                ptl.GeneralProfileIDC,
		GeneralProfileCompatibilityFlags: ptl.GeneralProfileCompatibilityFlags,
		GeneralConstraintIndicatorFlags:  ptl.GeneralConstraintIndicatorFlags,
		GeneralLevelIDC:                  ptl.GeneralLevelIDC,
	}
}

func maxBitDepthMinus8(bitDepth byte) byte {
	if bitDepth >= 8 {
		return bitDepth - 8
	}
	return 0
}

// subLayerPresenceMask returns the 7-bit sub_layer_presence_flags value with
// the bits for temporal ids 0..maxTid set.
func subLayerPresenceMask(maxTid byte) byte {
	if maxTid >= 6 {
		return 0x7f
	}
	return byte((1 << (maxTid + 1)) - 1)
}

func popcount16(v uint16) int {
	count := 0
	for v != 0 {
		count += int(v & 1)
		v >>= 1
	}
	return count
}

func sameLayerSet(a, b map[byte]bool) bool {
	if len(a) != len(b) {
		return false
	}
	for id := range a {
		if !b[id] {
			return false
		}
	}
	return true
}

func sortedIDs(m map[byte]bool) []byte {
	out := make([]byte, 0, len(m))
	for id := range m {
		out = append(out, id)
	}
	// Insertion sort (at most 8 entries).
	for i := 1; i < len(out); i++ {
		for j := i; j > 0 && out[j-1] > out[j]; j-- {
			out[j-1], out[j] = out[j], out[j-1]
		}
	}
	return out
}
