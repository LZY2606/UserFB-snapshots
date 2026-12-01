package hevc

import "fmt"

// OLSLayer describes one layer of a resolved output layer set (OLS). The four
// index spaces of a multilayer VPS are kept separate: OLS index and layer-set
// index are handled by OperatingPoint, VpsLayerIdx is the position in the VPS
// extension layer lists, and NuhLayerID is nuh_layer_id in the NAL unit header.
type OLSLayer struct {
	NuhLayerID          byte
	VpsLayerIdx         byte
	IsOutputLayer       bool
	IsNecessaryLayer    bool
	ProfileTierLevelIdx byte
}

// OperatingPoint is the resolved description of one output layer set.
type OperatingPoint struct {
	OLSIdx      int
	LayerSetIdx int
	// Layers lists every layer of the referenced layer set in layer-set order.
	// Filter on IsNecessaryLayer to get the layers that must be decoded.
	Layers []OLSLayer
}

// NecessaryLayerIDs returns the nuh_layer_id values of the necessary layers,
// i.e. the output layers plus their direct and indirect reference layers.
func (op *OperatingPoint) NecessaryLayerIDs() []byte {
	var ids []byte
	for _, l := range op.Layers {
		if l.IsNecessaryLayer {
			ids = append(ids, l.NuhLayerID)
		}
	}
	return ids
}

// OutputLayerIDs returns the nuh_layer_id values of the output (displayed) layers.
func (op *OperatingPoint) OutputLayerIDs() []byte {
	var ids []byte
	for _, l := range op.Layers {
		if l.IsOutputLayer {
			ids = append(ids, l.NuhLayerID)
		}
	}
	return ids
}

// GetOperatingPoint resolves output layer set olsIdx to the layer set it
// references and the output/necessary-layer flags the VPS derives for it. It
// independently recomputes the direct/indirect reference closure from the
// output layers and rejects any mismatch with the VPS necessary-layer semantics
// or any dependency on a layer that is not part of the layer set.
func (v *VPS) GetOperatingPoint(olsIdx int) (*OperatingPoint, error) {
	if v.Extension == nil {
		return nil, fmt.Errorf("VPS has no multilayer extension, so it has no selectable operating points")
	}
	ext := v.Extension
	if olsIdx < 0 || olsIdx >= ext.NumOutputLayerSets {
		return nil, fmt.Errorf("operating point index %d is out of range [0, %d]",
			olsIdx, ext.NumOutputLayerSets-1)
	}
	lsIdx := ext.OlsLayerSetIdx[olsIdx]
	if lsIdx < 0 {
		return nil, fmt.Errorf("operating point %d has no retained layer set mapping", olsIdx)
	}
	n := ext.NumLayersInIdList[lsIdx]
	if n <= 0 || n > maxLayers {
		return nil, fmt.Errorf("layer set %d has invalid layer count %d", lsIdx, n)
	}

	op := &OperatingPoint{OLSIdx: olsIdx, LayerSetIdx: lsIdx}
	inSet := make(map[byte]bool, n)
	var outputIDs []byte
	for j := 0; j < n; j++ {
		nuhID := ext.LayerSetLayerIdList[lsIdx][j]
		vpsIdx := ext.LayerIdInVps[nuhID]
		inSet[nuhID] = true
		layer := OLSLayer{
			NuhLayerID:          nuhID,
			VpsLayerIdx:         vpsIdx,
			IsOutputLayer:       ext.OutputLayerFlag[olsIdx][j],
			IsNecessaryLayer:    ext.NecessaryLayersFlag[olsIdx][j],
			ProfileTierLevelIdx: ext.ProfileTierLevelIdx[olsIdx][j],
		}
		op.Layers = append(op.Layers, layer)
		if layer.IsOutputLayer {
			outputIDs = append(outputIDs, nuhID)
		}
	}
	if len(outputIDs) == 0 {
		return nil, fmt.Errorf("operating point %d signals no output layer", olsIdx)
	}

	// Recompute the reference closure from the output layers using the VPS
	// direct dependency flags, and check it against the signalled/derived
	// necessary-layer flags (Annex F.7.4.3.1.2, F-13).
	closure := v.dependencyClosure(outputIDs)
	for nuhID := range closure {
		if !inSet[nuhID] {
			return nil, fmt.Errorf("operating point %d requires nuh_layer_id %d through a dependency, "+
				"but that layer is not part of layer set %d", olsIdx, nuhID, lsIdx)
		}
	}
	for _, layer := range op.Layers {
		if layer.IsNecessaryLayer != closure[layer.NuhLayerID] {
			return nil, fmt.Errorf("necessary-layer mismatch for nuh_layer_id %d in operating point %d: "+
				"VPS says %t, reference closure says %t",
				layer.NuhLayerID, olsIdx, layer.IsNecessaryLayer, closure[layer.NuhLayerID])
		}
	}
	return op, nil
}

// dependencyClosure returns the seed nuh_layer_ids plus every layer reachable
// through direct (and therefore transitive) reference dependencies.
func (v *VPS) dependencyClosure(seedNuhIDs []byte) map[byte]bool {
	ext := v.Extension
	needed := make(map[byte]bool)
	stack := append([]byte(nil), seedNuhIDs...)
	for len(stack) > 0 {
		cur := stack[len(stack)-1]
		stack = stack[:len(stack)-1]
		if needed[cur] {
			continue
		}
		needed[cur] = true
		curVpsIdx := ext.LayerIdInVps[cur]
		for j := byte(0); j <= v.MaxLayersMinus1; j++ {
			if !ext.DirectDependencyFlag[curVpsIdx][j] {
				continue
			}
			refID := ext.LayerIdInNuh[j]
			if !needed[refID] {
				stack = append(stack, refID)
			}
		}
	}
	return needed
}
