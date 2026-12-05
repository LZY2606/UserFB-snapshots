package main

import (
	"fmt"
	"io"
	"os"

	"github.com/Eyevinn/mp4ff/avc"
	"github.com/Eyevinn/mp4ff/cmd/mp4ff-mvhevc/opproject"
	"github.com/Eyevinn/mp4ff/hevc"
)

// parseSelectedInput parses an Annex B or MP4 input and projects it onto the
// selected source VPS OLS. The returned mvhevcInput carries projected sample
// payloads, projected configuration buckets and the projected oinf/linf plan.
func parseSelectedInput(inPath string, opts *addOptions, w io.Writer) (*mvhevcInput, error) {
	ols := int(opts.ols)
	if isMp4Input(inPath) {
		inp, err := parseMp4Input(inPath, w)
		if err != nil {
			return nil, err
		}
		if err := applySelectionToMp4(inp, ols, w); err != nil {
			return nil, err
		}
		return inp, nil
	}
	if opts.fps <= 0 {
		return nil, fmt.Errorf("-fps is required for Annex B input")
	}
	return parseAnnexBSelected(inPath, opts.fps, ols, w)
}

// parseAnnexBSelected reads an Annex B bitstream, resolves the selected OLS,
// groups all NALs into access units with SEI/AUD boundary semantics and
// projects both the sample payloads and the parameter-set configuration onto
// the retained layer closure.
func parseAnnexBSelected(inPath string, fps float64, ols int, w io.Writer) (*mvhevcInput, error) {
	data, err := os.ReadFile(inPath)
	if err != nil {
		return nil, fmt.Errorf("could not read input: %w", err)
	}
	fmt.Fprintf(w, "Parsing Annex B bitstream (%d bytes, OLS %d)...\n", len(data), ols)

	allNalus := avc.ExtractNalusFromByteStream(data)
	if len(allNalus) == 0 {
		return nil, fmt.Errorf("no NALUs found in bitstream")
	}
	fmt.Fprintf(w, "Found %d NALUs\n", len(allNalus))

	var vpsNalu []byte
	for _, nalu := range allNalus {
		if len(nalu) >= 2 && hevc.ParseNaluHeader(nalu).Type == hevc.NALU_VPS {
			vpsNalu = nalu
			break
		}
	}
	if vpsNalu == nil {
		return nil, fmt.Errorf("no VPS found in bitstream")
	}
	vps, err := hevc.ParseVPSNALUnit(vpsNalu)
	if err != nil {
		return nil, fmt.Errorf("VPS parse error: %w", err)
	}
	plan, err := opproject.Resolve(vps, ols)
	if err != nil {
		return nil, err
	}
	printSelectionSummary(w, plan)

	cfg, aus, err := opproject.GroupAnnexBAUs(allNalus)
	if err != nil {
		return nil, err
	}
	fmt.Fprintf(w, "Access units: %d\n", len(aus))
	if len(aus) == 0 {
		return nil, fmt.Errorf("no video access units found")
	}

	if len(cfg.VPS) == 0 {
		return nil, fmt.Errorf("no VPS parameter set available for selected OLS %d", ols)
	}
	if err := validateConfigLayers(cfg.SPS, cfg.PPS, plan.KeepOrdered); err != nil {
		return nil, err
	}
	if err := opproject.ValidateAULayers(aus, plan.Keep); err != nil {
		return nil, err
	}

	parsedSPS, err := hevc.ParseSPSNALUnit(cfg.SPS[0][0])
	if err != nil {
		return nil, fmt.Errorf("base SPS parse error: %w", err)
	}
	imgW, imgH := parsedSPS.ImageSize()
	timeScale, sampleDur := fpsToTimescale(fps)

	var samples []mvhevcSample
	for i, au := range aus {
		payload, size := opproject.SerializeAU(au, plan.Keep)
		if size == 0 {
			return nil, fmt.Errorf("access unit %d contains no NALs for selected OLS %d", i+1, ols)
		}
		sync := false
		for _, tn := range au.Nalus {
			if plan.Keep[tn.LayerID] && tn.LayerID == 0 && tn.Type <= 31 && opproject.IsIRAPSlice(tn.Type) {
				sync = true
				break
			}
		}
		samples = append(samples, mvhevcSample{data: payload, size: size, isSync: sync})
	}

	inp := &mvhevcInput{
		baseVPS:       cfg.VPS,
		vps:           vps,
		width:         uint16(imgW),
		height:        uint16(imgH),
		timeScale:     timeScale,
		sampleDur:     sampleDur,
		samples:       samples,
		opPlan:        plan,
		nalLengthSize: 4,
	}
	for _, lid := range plan.KeepOrdered {
		if lid == 0 {
			inp.baseSPS = cfg.SPS[0]
			inp.basePPS = cfg.PPS[0]
			continue
		}
		inp.enhSPS = append(inp.enhSPS, cfg.SPS[lid]...)
		inp.enhPPS = append(inp.enhPPS, cfg.PPS[lid]...)
	}

	fmt.Fprintf(w, "Projected samples: %d (retained layers %v, output layers %v, output views %d)\n",
		len(samples), plan.KeepOrdered, plan.OutputIDs, plan.OutputViewCount)
	return inp, nil
}

// applySelectionToMp4 projects an already parsed self-contained MP4 input onto
// the selected OLS: sample NALs are filtered and re-length-prefixed, and the
// hvcC/lhvC parameter sets (including existing config SEI) are projected by
// their NAL layer id. Timing, ctts and sync positions stay untouched.
func applySelectionToMp4(inp *mvhevcInput, ols int, w io.Writer) error {
	if err := validateMp4SelectionScope(inp); err != nil {
		return err
	}
	plan, err := opproject.Resolve(inp.vps, ols)
	if err != nil {
		return err
	}
	printSelectionSummary(w, plan)

	lengthSize := inp.nalLengthSize
	if lengthSize <= 0 {
		lengthSize = 4
	}
	for i := range inp.samples {
		if err := opproject.ValidateSampleLayers(inp.samples[i].data, lengthSize, plan.Keep, i+1); err != nil {
			return err
		}
		filtered, err := opproject.FilterSampleNalus(inp.samples[i].data, lengthSize, plan.Keep)
		if err != nil {
			return fmt.Errorf("sample %d: %w", i+1, err)
		}
		inp.samples[i].data = filtered
		inp.samples[i].size = uint32(len(filtered))
	}

	baseSPS, basePPS, baseSEI, enhSPS, enhPPS, enhSEI, err := projectConfigBuckets(inp, plan)
	if err != nil {
		return err
	}
	inp.baseSPS = baseSPS
	inp.basePPS = basePPS
	inp.baseSEI = baseSEI
	inp.enhSPS = enhSPS
	inp.enhPPS = enhPPS
	inp.enhSEI = enhSEI
	inp.opPlan = plan

	fmt.Fprintf(w, "Projected %d samples onto OLS %d (retained layers %v, output layers %v, output views %d)\n",
		len(inp.samples), ols, plan.KeepOrdered, plan.OutputIDs, plan.OutputViewCount)
	return nil
}

// projectConfigBuckets routes the extracted configuration NALs by their
// nuh_layer_id and the selected layer set. The VPS bytes are intentionally not
// projected: the original VPS (with all its OLS numbering) is carried as-is.
func projectConfigBuckets(inp *mvhevcInput, plan *opproject.Plan) (baseSPS, basePPS, baseSEI, enhSPS, enhPPS, enhSEI [][]byte, err error) {
	spsByLayer := map[byte][][]byte{}
	ppsByLayer := map[byte][][]byte{}
	seiByLayer := map[byte][][]byte{}
	route := func(nalus [][]byte, dst map[byte][][]byte) {
		for _, nalu := range nalus {
			if len(nalu) < 2 {
				continue
			}
			lid := hevc.ParseNaluHeader(nalu).LayerID
			if plan.Keep[lid] {
				dst[lid] = append(dst[lid], nalu)
			}
		}
	}
	route(inp.baseSPS, spsByLayer)
	route(inp.enhSPS, spsByLayer)
	route(inp.basePPS, ppsByLayer)
	route(inp.enhPPS, ppsByLayer)
	route(inp.baseSEI, seiByLayer)
	route(inp.enhSEI, seiByLayer)

	for _, lid := range plan.KeepOrdered {
		if len(spsByLayer[lid]) == 0 || len(ppsByLayer[lid]) == 0 {
			return nil, nil, nil, nil, nil, nil,
				fmt.Errorf("selected OLS %d requires SPS/PPS for layer %d but the decoder configuration is missing them",
					plan.OLSIndex, lid)
		}
		if lid == 0 {
			baseSPS = append(baseSPS, spsByLayer[lid]...)
			basePPS = append(basePPS, ppsByLayer[lid]...)
			baseSEI = append(baseSEI, seiByLayer[lid]...)
		} else {
			enhSPS = append(enhSPS, spsByLayer[lid]...)
			enhPPS = append(enhPPS, ppsByLayer[lid]...)
			enhSEI = append(enhSEI, seiByLayer[lid]...)
		}
	}
	return baseSPS, basePPS, baseSEI, enhSPS, enhPPS, enhSEI, nil
}

// validateConfigLayers checks that every retained layer has SPS and PPS in the
// Annex B configuration maps.
func validateConfigLayers(sps, pps map[byte][][]byte, keepOrdered []byte) error {
	for _, lid := range keepOrdered {
		if len(sps[lid]) == 0 {
			return fmt.Errorf("selected operating point requires layer %d but no SPS for that layer was found", lid)
		}
		if len(pps[lid]) == 0 {
			return fmt.Errorf("selected operating point requires layer %d but no PPS for that layer was found", lid)
		}
	}
	return nil
}

// validateMp4SelectionScope rejects MP4 inputs outside the supported scope of
// the OLS projection: fragmented files, multiple video tracks or HEVC sample
// entries, and variable sample durations. Such inputs must fail explicitly
// instead of producing a misleading partial output.
func validateMp4SelectionScope(inp *mvhevcInput) error {
	if inp.fragmented {
		return fmt.Errorf("fragmented MP4 input is not supported by -ols; use a progressive self-contained MP4")
	}
	if inp.videoTrackCount > 1 {
		return fmt.Errorf("-ols supports a single video track, but the input has %d video tracks", inp.videoTrackCount)
	}
	if inp.hevcSampleEntries != 1 {
		return fmt.Errorf("-ols requires exactly one HEVC sample entry with hvcC, found %d", inp.hevcSampleEntries)
	}
	stts := inp.stbl.Stts
	if stts == nil || len(stts.SampleTimeDelta) == 0 {
		return fmt.Errorf("could not determine a fixed sample duration from stts")
	}
	delta := stts.SampleTimeDelta[0]
	for _, d := range stts.SampleTimeDelta[1:] {
		if d != delta {
			return fmt.Errorf("variable sample duration is not supported by -ols (stts deltas %v)", stts.SampleTimeDelta)
		}
	}
	var countSum uint32
	for _, n := range stts.SampleCount {
		countSum += n
	}
	if int(countSum) != len(inp.samples) {
		return fmt.Errorf("stts sample count %d does not match the %d read samples", countSum, len(inp.samples))
	}
	return nil
}

func printSelectionSummary(w io.Writer, plan *opproject.Plan) {
	fmt.Fprintf(w, "Selected source OLS %d -> layer set %d\n", plan.OLSIndex, plan.LayerSetIdx)
	fmt.Fprintf(w, "  retained decoding layers: %v (closure of output layers %v)\n",
		plan.KeepOrdered, plan.OutputIDs)
	fmt.Fprintf(w, "  output view count (distinct view_order_index of output layers): %d\n", plan.OutputViewCount)
}
