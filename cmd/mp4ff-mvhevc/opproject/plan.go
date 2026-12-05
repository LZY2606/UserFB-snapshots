// Package opproject implements HEVC output-layer-set (OLS) selection and NAL
// projection for the mp4ff-mvhevc add command.
//
// The four index spaces involved in a layered VPS are kept strictly separate:
//   - OLS number: the position of an output layer set in vps_extension()
//     (the -ols argument and the OutputLayerSetIdx written into oinf);
//   - layer-set index: the layer set defined by vps_num_layer_sets_minus1 /
//     layer_id_included_flag that an OLS references (possibly reused by
//     several additional OLSs);
//   - VPS layer position: the index i in the VPS extension layer arrays
//     (0..vps_max_layers_minus1);
//   - nuh_layer_id: the 6-bit layer id in the NAL unit header (may be
//     non-contiguous, e.g. 0, 2, 5, 7).
package opproject

import (
	"fmt"

	"github.com/Eyevinn/mp4ff/hevc"
	"github.com/Eyevinn/mp4ff/mp4"
)

// MaxSupportedLayers is the supported number of VPS layers.
const MaxSupportedLayers = 8

// MaxSupportedOLS is the supported number of layer sets / output layer sets.
const MaxSupportedOLS = 8

// Plan is the resolved projection of one selected source OLS.
type Plan struct {
	// OLSIndex is the source VPS OLS number selected with -ols. It is preserved
	// as the oinf OutputLayerSetIdx in the output.
	OLSIndex int
	// LayerSetIdx is the layer-set index actually referenced by OLSIndex.
	LayerSetIdx int

	// Keep is the retained nuh_layer_id set: the output layers plus their
	// direct/indirect dependency closure (the VPS necessary layers).
	Keep map[byte]bool
	// KeepOrdered lists retained nuh_layer_ids in VPS layer-position order.
	KeepOrdered []byte
	// OutputIDs are the displayed (output) nuh_layer_ids, in OLS list order.
	OutputIDs []byte
	// OutputViewCount is the number of distinct view_order_index values among
	// the OUTPUT layers only (not the necessary dependency layers).
	OutputViewCount int

	// Oinf is the projected oinf sample group entry: exactly one operating
	// point (the selected source OLS) and only the retained dependency layers.
	Oinf *mp4.OinfSampleGroupEntry
	// Linf is the projected linf sample group entry covering retained layers.
	Linf *mp4.LinfSampleGroupEntry

	// SourcePtlIndex maps each retained layer id to its index in the source
	// VPS PTL table (the same index space as BuildOinfFromVPS uses).
	SourcePtlIndex map[byte]byte
}

// Resolve validates the VPS and the selected OLS number and computes the layer
// closure and the projected oinf/linf entries. It returns an error for inputs
// outside the supported scope or for inconsistent VPS semantics.
func Resolve(vps *hevc.VPS, ols int) (*Plan, error) {
	if vps == nil {
		return nil, fmt.Errorf("no VPS available for OLS selection")
	}
	ext := vps.Extension
	if ext == nil {
		return nil, fmt.Errorf("-ols requires a multilayer VPS with a vps_extension() carrying output layer sets")
	}
	numLayers := vps.GetNumLayers()
	if numLayers > MaxSupportedLayers {
		return nil, fmt.Errorf("VPS has %d layers; supported maximum is %d", numLayers, MaxSupportedLayers)
	}
	numLayerSets := int(vps.NumLayerSetsMinus1) + 1
	if numLayerSets > MaxSupportedOLS {
		return nil, fmt.Errorf("VPS has %d layer sets; supported maximum is %d", numLayerSets, MaxSupportedOLS)
	}
	if ext.NumOutputLayerSets > MaxSupportedOLS {
		return nil, fmt.Errorf("VPS has %d output layer sets; supported maximum is %d",
			ext.NumOutputLayerSets, MaxSupportedOLS)
	}
	if ols < 0 || ols >= len(ext.OLSs) {
		return nil, fmt.Errorf("invalid -ols %d: VPS has %d output layer set(s), valid OLS numbers are 0..%d",
			ols, len(ext.OLSs), len(ext.OLSs)-1)
	}
	olsInfo := ext.OLSs[ols]
	if olsInfo.LayerSetIdx < 0 || olsInfo.LayerSetIdx >= numLayerSets {
		return nil, fmt.Errorf("OLS %d references layer set %d outside 0..%d",
			ols, olsInfo.LayerSetIdx, numLayerSets-1)
	}
	if len(olsInfo.Layers) == 0 {
		return nil, fmt.Errorf("OLS %d references an empty layer set %d", ols, olsInfo.LayerSetIdx)
	}

	// Map nuh_layer_id <-> VPS layer position.
	vpsIdxOf := make(map[byte]int, numLayers)
	for i := 0; i < numLayers; i++ {
		lid := ext.LayerIdInNuh[i]
		vpsIdxOf[lid] = i
	}

	// Direct dependency graph over VPS layer positions.
	directDeps := func(vi int) []int {
		var deps []int
		for j := 0; j < vi && j < MaxSupportedLayers; j++ {
			if ext.DirectDependencyFlag[vi][j] {
				deps = append(deps, j)
			}
		}
		return deps
	}

	// Closure from the output flags via direct/indirect references.
	closure := make(map[int]bool)
	var seeds []int
	outputSet := make(map[byte]bool)
	for _, l := range olsInfo.Layers {
		vi, ok := vpsIdxOf[l.LayerID]
		if !ok {
			return nil, fmt.Errorf("OLS %d lists layer id %d that is not mapped in the VPS layer array",
				ols, l.LayerID)
		}
		if l.OutputFlag {
			seeds = append(seeds, vi)
			outputSet[l.LayerID] = true
		}
	}
	if len(seeds) == 0 {
		return nil, fmt.Errorf("OLS %d has no output layer", ols)
	}
	var walk func(vi int) error
	walk = func(vi int) error {
		if closure[vi] {
			return nil
		}
		closure[vi] = true
		for _, dep := range directDeps(vi) {
			if dep < 0 || dep >= numLayers {
				return fmt.Errorf("layer %d has illegal dependency on VPS layer position %d",
					ext.LayerIdInNuh[vi], dep)
			}
			if err := walk(dep); err != nil {
				return err
			}
		}
		return nil
	}
	for _, vi := range seeds {
		if err := walk(vi); err != nil {
			return nil, err
		}
	}

	// Every closure layer must be a member of the referenced layer set, and
	// the parser-derived necessary flags must agree with the closure.
	listByLayer := make(map[byte]hevc.OLSLayerInfo, len(olsInfo.Layers))
	for _, l := range olsInfo.Layers {
		listByLayer[l.LayerID] = l
	}
	for vi := range closure {
		lid := ext.LayerIdInNuh[vi]
		l, ok := listByLayer[lid]
		if !ok {
			return nil, fmt.Errorf("OLS %d output layer closure requires layer %d which is not in layer set %d",
				ols, lid, olsInfo.LayerSetIdx)
		}
		if l.NecessaryFlag != closure[vi] {
			return nil, fmt.Errorf("OLS %d necessary-layer semantics inconsistent for layer %d: VPS flag=%v closure=%v",
				ols, lid, l.NecessaryFlag, closure[vi])
		}
	}
	for _, l := range olsInfo.Layers {
		vi := vpsIdxOf[l.LayerID]
		if l.NecessaryFlag && !closure[vi] {
			return nil, fmt.Errorf("OLS %d marks layer %d necessary but the reference closure does not include it",
				ols, l.LayerID)
		}
	}

	keep := make(map[byte]bool, len(closure))
	var keepOrdered []byte
	for vi := 0; vi < numLayers; vi++ {
		if closure[vi] {
			lid := ext.LayerIdInNuh[vi]
			keep[lid] = true
			keepOrdered = append(keepOrdered, lid)
		}
	}
	if !keep[0] {
		return nil, fmt.Errorf("OLS %d selection does not include base layer 0; non-base-only operating points are not supported", ols)
	}

	var outputIDs []byte
	viewSeen := make(map[byte]bool)
	outputViewCount := 0
	for _, l := range olsInfo.Layers {
		if !l.OutputFlag {
			continue
		}
		outputIDs = append(outputIDs, l.LayerID)
		vi := vpsIdxOf[l.LayerID]
		view := viewOrderIndex(ext, vi)
		if !viewSeen[view] {
			viewSeen[view] = true
			outputViewCount++
		}
	}

	plan := &Plan{
		OLSIndex:        ols,
		LayerSetIdx:     olsInfo.LayerSetIdx,
		Keep:            keep,
		KeepOrdered:     keepOrdered,
		OutputIDs:       outputIDs,
		OutputViewCount: outputViewCount,
		SourcePtlIndex:  make(map[byte]byte),
	}

	oinf, linf, err := buildProjectedGroups(vps, ext, plan, olsInfo, vpsIdxOf)
	if err != nil {
		return nil, err
	}
	plan.Oinf = oinf
	plan.Linf = linf
	return plan, nil
}

// sourcePTLTable builds the source PTL record table with the same indexing as
// mp4.BuildOinfFromVPS: index 0 is the VPS header PTL, index i>0 is
// ExtProfileTierLevels[i-1] (which includes the optional base-layer-internal
// extension PTL followed by the num_profile_tier_level loop records).
func sourcePTLTable(vps *hevc.VPS, ext *hevc.VPSExtension) []mp4.OinfPTL {
	table := make([]mp4.OinfPTL, 0, ext.NumProfileTierLevel)
	for i := 0; i < ext.NumProfileTierLevel; i++ {
		ptl := vps.ProfileTierLevel
		if i > 0 && i-1 < len(ext.ExtProfileTierLevels) {
			ptl = ext.ExtProfileTierLevels[i-1]
		}
		table = append(table, oinfPTLFromHEVC(ptl))
	}
	return table
}

func oinfPTLFromHEVC(p hevc.ProfileTierLevel) mp4.OinfPTL {
	return mp4.OinfPTL{
		GeneralProfileSpace:              p.GeneralProfileSpace,
		GeneralTierFlag:                  p.GeneralTierFlag,
		GeneralProfileIDC:                p.GeneralProfileIDC,
		GeneralProfileCompatibilityFlags: p.GeneralProfileCompatibilityFlags,
		GeneralConstraintIndicatorFlags:  p.GeneralConstraintIndicatorFlags,
		GeneralLevelIDC:                  p.GeneralLevelIDC,
	}
}

// buildProjectedGroups constructs the output oinf (single selected OP with
// remapped PTL indices) and linf (retained layers only).
func buildProjectedGroups(vps *hevc.VPS, ext *hevc.VPSExtension, plan *Plan,
	olsInfo hevc.OLSInfo, vpsIdxOf map[byte]int,
) (*mp4.OinfSampleGroupEntry, *mp4.LinfSampleGroupEntry, error) {
	srcPTLs := sourcePTLTable(vps, ext)
	mask := vps.ScalabilityMaskBits()
	numDims := popcount16(mask)

	ptlRemap := make(map[byte]byte)
	var outPTLs []mp4.OinfPTL
	resolvePTL := func(srcIdx byte, layerID byte) (byte, error) {
		if int(srcIdx) >= len(srcPTLs) {
			return 0, fmt.Errorf("OLS %d layer %d references PTL index %d but VPS carries %d PTL records",
				plan.OLSIndex, layerID, srcIdx, len(srcPTLs))
		}
		if ni, ok := ptlRemap[srcIdx]; ok {
			return ni, nil
		}
		ni := byte(len(outPTLs))
		ptlRemap[srcIdx] = ni
		outPTLs = append(outPTLs, srcPTLs[srcIdx])
		plan.SourcePtlIndex[layerID] = srcIdx
		return ni, nil
	}

	op := mp4.OinfOperatingPoint{OutputLayerSetIdx: uint16(plan.OLSIndex)}
	var maxTid byte
	var minW, minH, maxW, maxH uint16
	var maxChroma, maxBitDepth byte
	for _, l := range olsInfo.Layers {
		if !l.NecessaryFlag {
			continue
		}
		ptlIdx, err := resolvePTL(l.PtlIdx, l.LayerID)
		if err != nil {
			return nil, nil, err
		}
		op.Layers = append(op.Layers, mp4.OinfOPLayer{
			PtlIdx:        ptlIdx,
			LayerID:       l.LayerID,
			IsOutputLayer: l.OutputFlag,
		})
		vi := vpsIdxOf[l.LayerID]
		if ext.SubLayersVpsMaxMinus1[vi] > maxTid {
			maxTid = ext.SubLayersVpsMaxMinus1[vi]
		}
		fmtIdx := ext.RepFormatIdx[vi]
		if int(fmtIdx) < len(ext.RepFormats) {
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
	if len(op.Layers) == 0 {
		return nil, nil, fmt.Errorf("OLS %d has no necessary layers", plan.OLSIndex)
	}
	op.MaxTemporalID = maxTid
	op.MinPicWidth = minW
	op.MinPicHeight = minH
	op.MaxPicWidth = maxW
	op.MaxPicHeight = maxH
	op.MaxChromaFormat = maxChroma
	if maxBitDepth >= 8 {
		op.MaxBitDepthMinus8 = maxBitDepth - 8
	}

	oinf := &mp4.OinfSampleGroupEntry{
		ScalabilityMask:   mask,
		ProfileTierLevels: outPTLs,
		OperatingPoints:   []mp4.OinfOperatingPoint{op},
	}

	// Dependency layers: retained layers in VPS position order with their
	// direct reference layer ids (all of which are in the closure).
	for _, lid := range plan.KeepOrdered {
		vi := vpsIdxOf[lid]
		dep := mp4.OinfDependencyLayer{LayerID: lid}
		for j := 0; j < vi && j < MaxSupportedLayers; j++ {
			if ext.DirectDependencyFlag[vi][j] {
				dep.DependsOnLayers = append(dep.DependsOnLayers, ext.LayerIdInNuh[j])
			}
		}
		dimIdx := 0
		for k := 0; k < 16; k++ {
			if mask&(1<<k) != 0 {
				if dimIdx < len(ext.DimensionId[vi]) {
					dep.DimensionIds = append(dep.DimensionIds, ext.DimensionId[vi][dimIdx])
				}
				dimIdx++
			}
		}
		for len(dep.DimensionIds) < numDims {
			dep.DimensionIds = append(dep.DimensionIds, 0)
		}
		oinf.DependencyLayers = append(oinf.DependencyLayers, dep)
	}

	linf := &mp4.LinfSampleGroupEntry{}
	for _, lid := range plan.KeepOrdered {
		vi := vpsIdxOf[lid]
		maxTid := ext.SubLayersVpsMaxMinus1[vi]
		linf.Layers = append(linf.Layers, mp4.LinfLayerEntry{
			LayerID:               lid,
			MinTemporalID:         0,
			MaxTemporalID:         maxTid,
			SubLayerPresenceFlags: subLayerPresenceMask(maxTid),
		})
	}
	return oinf, linf, nil
}

// viewOrderIndex returns the view_order_index scalability dimension value
// (scalability mask bit 1) for a VPS layer position.
func viewOrderIndex(ext *hevc.VPSExtension, layerIdx int) byte {
	dimIdx := 0
	for j := 0; j < 16; j++ {
		if ext.ScalabilityMask[j] {
			if j == 1 {
				return ext.DimensionId[layerIdx][dimIdx]
			}
			dimIdx++
		}
	}
	return 0
}

func popcount16(v uint16) int {
	n := 0
	for v != 0 {
		n += int(v & 1)
		v >>= 1
	}
	return n
}

func subLayerPresenceMask(maxTid byte) byte {
	if maxTid >= 6 {
		return 0x7f
	}
	return byte((1 << (maxTid + 1)) - 1)
}
