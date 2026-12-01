package mp4

import (
	"fmt"

	"github.com/Eyevinn/mp4ff/hevc"
)

// BuildOinfFromVPS builds an Operating Points Information sample group entry
// ('oinf', ISO/IEC 14496-15 Sec. 9.6.2) from a parsed layered VPS. It requires
// the VPS to carry a multilayer extension (vps.Extension != nil), as produced for
// an MV-HEVC/SHVC bitstream. The derivation follows GPAC's naludmx_set_hevc_oinf.
func BuildOinfFromVPS(vps *hevc.VPS) (*OinfSampleGroupEntry, error) {
	if vps == nil || vps.Extension == nil {
		return nil, fmt.Errorf("oinf requires a multilayer VPS with a parsed extension")
	}
	ext := vps.Extension
	e := &OinfSampleGroupEntry{ScalabilityMask: vps.ScalabilityMaskBits()}

	// Profile tier levels: index 0 is the base layer PTL, the rest are the
	// extension PTLs parsed from vps_extension().
	for i := 0; i < ext.NumProfileTierLevel; i++ {
		ptl := vps.ProfileTierLevel
		if i > 0 {
			if i-1 >= len(ext.ExtProfileTierLevels) {
				break
			}
			ptl = ext.ExtProfileTierLevels[i-1]
		}
		e.ProfileTierLevels = append(e.ProfileTierLevels, OinfPTL{
			GeneralProfileSpace:              ptl.GeneralProfileSpace,
			GeneralTierFlag:                  ptl.GeneralTierFlag,
			GeneralProfileIDC:                ptl.GeneralProfileIDC,
			GeneralProfileCompatibilityFlags: ptl.GeneralProfileCompatibilityFlags,
			GeneralConstraintIndicatorFlags:  ptl.GeneralConstraintIndicatorFlags,
			GeneralLevelIDC:                  ptl.GeneralLevelIDC,
		})
	}

	numDims := popcount16(e.ScalabilityMask)

	// One operating point per output layer set. For MV-HEVC without additional
	// OLSs the OLS index equals its layer-set index; otherwise the retained
	// OlsLayerSetIdx mapping resolves which layer set (and therefore which
	// layer id list) each OLS references.
	numOLS := ext.NumOutputLayerSets
	if numOLS > len(ext.NumNecessaryLayers) {
		numOLS = len(ext.NumNecessaryLayers)
	}
	for i := 0; i < numOLS; i++ {
		op := OinfOperatingPoint{OutputLayerSetIdx: uint16(i)}
		lsIdx := ext.OlsLayerSetIdx[i]
		if lsIdx < 0 {
			lsIdx = i
		}
		numInSet := ext.NumLayersInIdList[lsIdx]
		if numInSet > len(ext.LayerSetLayerIdList[lsIdx]) {
			numInSet = len(ext.LayerSetLayerIdList[lsIdx])
		}
		var minW, minH, maxW, maxH uint16
		var maxChroma, maxBitDepth, maxTid byte
		// List the necessary layers of the OLS, keyed by their nuh_layer_id.
		for k := 0; k < numInSet; k++ {
			if !ext.NecessaryLayersFlag[i][k] {
				continue
			}
			nuhLayerID := ext.LayerSetLayerIdList[lsIdx][k]
			vpsIdx := ext.LayerIdInVps[nuhLayerID]
			op.Layers = append(op.Layers, OinfOPLayer{
				PtlIdx:        ext.ProfileTierLevelIdx[i][k],
				LayerID:       nuhLayerID,
				IsOutputLayer: ext.OutputLayerFlag[i][k],
			})
			if ext.SubLayersVpsMaxMinus1[vpsIdx] > maxTid {
				maxTid = ext.SubLayersVpsMaxMinus1[vpsIdx]
			}
			fmtIdx := ext.RepFormatIdx[vpsIdx]
			if int(fmtIdx) >= len(ext.RepFormats) {
				continue
			}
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
		op.MaxTemporalID = maxTid
		op.MinPicWidth = minW
		op.MinPicHeight = minH
		op.MaxPicWidth = maxW
		op.MaxPicHeight = maxH
		op.MaxChromaFormat = maxChroma
		if maxBitDepth >= 8 {
			op.MaxBitDepthMinus8 = maxBitDepth - 8
		}
		e.OperatingPoints = append(e.OperatingPoints, op)
	}

	// Dependency layers: one entry per layer with its direct reference layers and
	// the dimension IDs corresponding to the set scalability_mask bits.
	for i := 0; i <= int(vps.MaxLayersMinus1) && i < len(ext.LayerIdInNuh); i++ {
		nuhLID := ext.LayerIdInNuh[i]
		dep := OinfDependencyLayer{LayerID: nuhLID}
		for j := byte(0); j < ext.NumDirectRefLayers[nuhLID] && int(j) < len(ext.IdDirectRefLayers[nuhLID]); j++ {
			dep.DependsOnLayers = append(dep.DependsOnLayers, ext.IdDirectRefLayers[nuhLID][j])
		}
		dimIdx := 0
		for k := 0; k < 16; k++ {
			if e.ScalabilityMask&(1<<k) != 0 {
				if dimIdx < len(ext.DimensionId[i]) {
					dep.DimensionIds = append(dep.DimensionIds, ext.DimensionId[i][dimIdx])
				}
				dimIdx++
			}
		}
		for len(dep.DimensionIds) < numDims {
			dep.DimensionIds = append(dep.DimensionIds, 0)
		}
		e.DependencyLayers = append(e.DependencyLayers, dep)
	}

	return e, nil
}

// BuildLinfFromVPS builds a Layer Information sample group entry ('linf',
// ISO/IEC 14496-15 Sec. 4.15) covering all layers of a layered VPS. It requires
// the VPS to carry a multilayer extension. maxTemporalIDs optionally gives the
// observed max temporal id per VPS layer index; a missing entry falls back to the
// VPS-signalled sub_layers_vps_max_minus1 for that layer.
func BuildLinfFromVPS(vps *hevc.VPS, maxTemporalIDs []byte) (*LinfSampleGroupEntry, error) {
	if vps == nil || vps.Extension == nil {
		return nil, fmt.Errorf("linf requires a multilayer VPS with a parsed extension")
	}
	ext := vps.Extension
	e := &LinfSampleGroupEntry{}
	numLayers := int(vps.MaxLayersMinus1) + 1
	for i := 0; i < numLayers && i < len(ext.LayerIdInNuh); i++ {
		maxTid := ext.SubLayersVpsMaxMinus1[i]
		if i < len(maxTemporalIDs) {
			maxTid = maxTemporalIDs[i]
		}
		e.Layers = append(e.Layers, LinfLayerEntry{
			LayerID:               ext.LayerIdInNuh[i],
			MinTemporalID:         0,
			MaxTemporalID:         maxTid,
			SubLayerPresenceFlags: subLayerPresenceMask(maxTid),
		})
	}
	return e, nil
}

// subLayerPresenceMask returns the 7-bit sub_layer_presence_flags value with the
// bits for temporal ids 0..maxTid set.
func subLayerPresenceMask(maxTid byte) byte {
	if maxTid >= 6 {
		return 0x7f
	}
	return byte((1 << (maxTid + 1)) - 1)
}

// oinfPTLRecord copies the profile/tier/level fields that the oinf box carries.
func oinfPTLRecord(ptl hevc.ProfileTierLevel) OinfPTL {
	return OinfPTL{
		GeneralProfileSpace:              ptl.GeneralProfileSpace,
		GeneralTierFlag:                  ptl.GeneralTierFlag,
		GeneralProfileIDC:                ptl.GeneralProfileIDC,
		GeneralProfileCompatibilityFlags: ptl.GeneralProfileCompatibilityFlags,
		GeneralConstraintIndicatorFlags:  ptl.GeneralConstraintIndicatorFlags,
		GeneralLevelIDC:                  ptl.GeneralLevelIDC,
	}
}

// sourcePTL returns the VPS profile/tier/level record with the given source PTL
// index: 0 is the base VPS PTL, higher indices address the extension PTLs.
func sourcePTL(vps *hevc.VPS, sourceIdx byte) (hevc.ProfileTierLevel, bool) {
	if sourceIdx == 0 {
		return vps.ProfileTierLevel, true
	}
	i := int(sourceIdx) - 1
	if i < len(vps.Extension.ExtProfileTierLevels) {
		return vps.Extension.ExtProfileTierLevels[i], true
	}
	return hevc.ProfileTierLevel{}, false
}

// BuildOinfForOperatingPoint builds an oinf entry limited to one resolved
// operating point and its retained (necessary) layers. The output keeps the
// source OLS index in OutputLayerSetIdx; only the PTL records actually
// referenced by the retained layers are emitted, renumbered with a consistent
// remap so every PtlIdx points at a record the box carries.
func BuildOinfForOperatingPoint(vps *hevc.VPS, op *hevc.OperatingPoint,
	maxTemporalIDs map[byte]byte) (*OinfSampleGroupEntry, error) {
	if vps == nil || vps.Extension == nil {
		return nil, fmt.Errorf("oinf requires a multilayer VPS with a parsed extension")
	}
	if op == nil {
		return nil, fmt.Errorf("oinf requires a resolved operating point")
	}
	ext := vps.Extension
	e := &OinfSampleGroupEntry{ScalabilityMask: vps.ScalabilityMaskBits()}

	// Collect the source PTL indices referenced by necessary layers, in the
	// order they first occur, and build an old-to-new index remap.
	ptlRemap := make(map[byte]byte)
	for _, layer := range op.Layers {
		if !layer.IsNecessaryLayer {
			continue
		}
		if _, seen := ptlRemap[layer.ProfileTierLevelIdx]; seen {
			continue
		}
		ptl, ok := sourcePTL(vps, layer.ProfileTierLevelIdx)
		if !ok {
			return nil, fmt.Errorf("operating point %d references missing VPS PTL index %d",
				op.OLSIdx, layer.ProfileTierLevelIdx)
		}
		newIdx := byte(len(e.ProfileTierLevels))
		ptlRemap[layer.ProfileTierLevelIdx] = newIdx
		e.ProfileTierLevels = append(e.ProfileTierLevels, oinfPTLRecord(ptl))
	}

	out := OinfOperatingPoint{OutputLayerSetIdx: uint16(op.OLSIdx)}
	retained := make(map[byte]bool)
	var minW, minH, maxW, maxH uint16
	var maxChroma, maxBitDepth, maxTid byte
	for _, layer := range op.Layers {
		if !layer.IsNecessaryLayer {
			continue
		}
		retained[layer.NuhLayerID] = true
		out.Layers = append(out.Layers, OinfOPLayer{
			PtlIdx:        ptlRemap[layer.ProfileTierLevelIdx],
			LayerID:       layer.NuhLayerID,
			IsOutputLayer: layer.IsOutputLayer,
		})
		vpsIdx := layer.VpsLayerIdx
		tid := ext.SubLayersVpsMaxMinus1[vpsIdx]
		if observed, ok := maxTemporalIDs[layer.NuhLayerID]; ok {
			tid = observed
		}
		if tid > maxTid {
			maxTid = tid
		}
		fmtIdx := ext.RepFormatIdx[vpsIdx]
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
	out.MaxTemporalID = maxTid
	out.MinPicWidth = minW
	out.MinPicHeight = minH
	out.MaxPicWidth = maxW
	out.MaxPicHeight = maxH
	out.MaxChromaFormat = maxChroma
	if maxBitDepth >= 8 {
		out.MaxBitDepthMinus8 = maxBitDepth - 8
	}
	e.OperatingPoints = append(e.OperatingPoints, out)

	// Dependency layer entries, restricted to retained layers and references
	// that survive the projection, in VPS layer order.
	numDims := popcount16(e.ScalabilityMask)
	for i := 0; i <= int(vps.MaxLayersMinus1) && i < len(ext.LayerIdInNuh); i++ {
		nuhLID := ext.LayerIdInNuh[i]
		if !retained[nuhLID] {
			continue
		}
		dep := OinfDependencyLayer{LayerID: nuhLID}
		for j := byte(0); j < ext.NumDirectRefLayers[nuhLID] && int(j) < len(ext.IdDirectRefLayers[nuhLID]); j++ {
			refID := ext.IdDirectRefLayers[nuhLID][j]
			if retained[refID] {
				dep.DependsOnLayers = append(dep.DependsOnLayers, refID)
			}
		}
		dimIdx := 0
		for k := 0; k < 16; k++ {
			if e.ScalabilityMask&(1<<k) != 0 {
				if dimIdx < len(ext.DimensionId[i]) {
					dep.DimensionIds = append(dep.DimensionIds, ext.DimensionId[i][dimIdx])
				}
				dimIdx++
			}
		}
		for len(dep.DimensionIds) < numDims {
			dep.DimensionIds = append(dep.DimensionIds, 0)
		}
		e.DependencyLayers = append(e.DependencyLayers, dep)
	}
	return e, nil
}

// BuildLinfForLayerIDs builds a linf entry covering only the given
// nuh_layer_ids, emitted in VPS layer order so the temporal-id information
// follows the original stream. A missing maxTemporalIDs entry falls back to the
// VPS-signalled sub_layers_vps_max_minus1 of the layer.
func BuildLinfForLayerIDs(vps *hevc.VPS, nuhLayerIDs []byte,
	maxTemporalIDs map[byte]byte) (*LinfSampleGroupEntry, error) {
	if vps == nil || vps.Extension == nil {
		return nil, fmt.Errorf("linf requires a multilayer VPS with a parsed extension")
	}
	ext := vps.Extension
	wanted := make(map[byte]bool, len(nuhLayerIDs))
	for _, id := range nuhLayerIDs {
		wanted[id] = true
	}
	e := &LinfSampleGroupEntry{}
	for i := 0; i <= int(vps.MaxLayersMinus1) && i < len(ext.LayerIdInNuh); i++ {
		nuhLID := ext.LayerIdInNuh[i]
		if !wanted[nuhLID] {
			continue
		}
		maxTid := ext.SubLayersVpsMaxMinus1[i]
		if observed, ok := maxTemporalIDs[nuhLID]; ok {
			maxTid = observed
		}
		e.Layers = append(e.Layers, LinfLayerEntry{
			LayerID:               nuhLID,
			MinTemporalID:         0,
			MaxTemporalID:         maxTid,
			SubLayerPresenceFlags: subLayerPresenceMask(maxTid),
		})
	}
	if len(e.Layers) != len(nuhLayerIDs) {
		return nil, fmt.Errorf("linf: %d of %d requested layers are known to the VPS",
			len(e.Layers), len(nuhLayerIDs))
	}
	return e, nil
}
