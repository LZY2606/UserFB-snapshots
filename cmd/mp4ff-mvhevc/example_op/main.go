// Command operating_point_example generates a four-layer non-contiguous
// MV-HEVC-style Annex B stream with an independent bit writer and shows the
// per-layer NAL counts before and after projecting it onto each source VPS
// output layer set (OLS). It uses only the mp4ff packages vendored in this
// module and performs no pixel decoding.
//
// Run from the repository root:
//
//	go run -mod=vendor ./cmd/mp4ff-mvhevc/example_op
package main

import (
	"fmt"
	"os"

	"github.com/Eyevinn/mp4ff/avc"
	"github.com/Eyevinn/mp4ff/cmd/mp4ff-mvhevc/opproject"
	"github.com/Eyevinn/mp4ff/hevc"
)

func main() {
	stream, err := opproject.DefaultDemoStream()
	if err != nil {
		fmt.Fprintf(os.Stderr, "generate demo stream: %v\n", err)
		os.Exit(1)
	}

	fmt.Printf("Generated demo Annex B: %d bytes, %d access units, VPS %d bytes\n",
		len(stream.AnnexB), stream.AUs, len(stream.VPSBytes))
	fmt.Printf("VPS layers=%d layer sets=%d OLSs=%d (non-contiguous nuh_layer_ids %v)\n\n",
		stream.VPS.GetNumLayers(), stream.VPS.NumLayerSetsMinus1+1,
		stream.VPS.Extension.NumOutputLayerSets, opproject.DemoLayerIDs)

	// Before selection: every NAL in the Annex B byte stream, tallied by the
	// nuh_layer_id in the NAL header (parameter sets and AU NALs included).
	rawNalus := avc.ExtractNalusFromByteStream(stream.AnnexB)
	before := map[byte]int{}
	for _, nalu := range rawNalus {
		if len(nalu) >= 2 {
			before[hevc.ParseNaluHeader(nalu).LayerID]++
		}
	}
	fmt.Println("Before -ols projection (all Annex B NALs, including parameter sets):")
	printCountRow(before)

	cfg, aus, err := opproject.GroupAnnexBAUs(rawNalus)
	if err != nil {
		fmt.Fprintf(os.Stderr, "group AUs: %v\n", err)
		os.Exit(1)
	}
	fmt.Printf("(parameter sets moved to config: VPS=%d, SPS layers=%v, PPS layers=%v; AUs=%d)\n",
		len(cfg.VPS), layerKeys(cfg.SPS), layerKeys(cfg.PPS), len(aus))

	// AU payload NALs before any layer filtering (the same population the
	// projected counts below are drawn from).
	beforeAU := map[byte]int{}
	for _, au := range aus {
		for _, tn := range au.Nalus {
			beforeAU[tn.LayerID]++
		}
	}
	fmt.Print("Before -ols projection (access-unit payload NALs only): ")
	printCountRow(beforeAU)
	fmt.Println()

	for ols := 0; ols < len(stream.VPS.Extension.OLSs); ols++ {
		plan, err := opproject.Resolve(stream.VPS, ols)
		if err != nil {
			fmt.Printf("OLS %d: resolve error: %v\n", ols, err)
			continue
		}
		after := map[byte]int{}
		for _, au := range aus {
			payload, _ := opproject.SerializeAU(au, plan.Keep)
			nalus, err := opproject.SampleNalus(payload, 4)
			if err != nil {
				fmt.Fprintf(os.Stderr, "parse projected AU: %v\n", err)
				os.Exit(1)
			}
			for _, tn := range nalus {
				after[tn.LayerID]++
			}
		}
		fmt.Printf("-ols %d: OLS->layer-set %d, retained decoding layers %v, output layers %v, output views=%d\n",
			ols, plan.LayerSetIdx, plan.KeepOrdered, plan.OutputIDs, plan.OutputViewCount)
		fmt.Print("    projected sample NAL counts by layer: ")
		printCountRow(after)
	}

	fmt.Println("\nThe -ols 3 operating point displays only layer 7 but keeps its")
	fmt.Println("dependency closure layers 2 and 0; the unrelated side-branch layer 5 is dropped.")
}

func printCountRow(counts map[byte]int) {
	ids := make([]byte, 0, len(counts))
	for id := range counts {
		ids = append(ids, id)
	}
	// Simple insertion sort for stable output.
	for i := 1; i < len(ids); i++ {
		for j := i; j > 0 && ids[j-1] > ids[j]; j-- {
			ids[j-1], ids[j] = ids[j], ids[j-1]
		}
	}
	for _, id := range ids {
		fmt.Printf("layer %d: %d  ", id, counts[id])
	}
	fmt.Println()
}

func layerKeys(m map[byte][][]byte) []byte {
	keys := make([]byte, 0, len(m))
	for k := range m {
		keys = append(keys, k)
	}
	for i := 1; i < len(keys); i++ {
		for j := i; j > 0 && keys[j-1] > keys[j]; j-- {
			keys[j-1], keys[j] = keys[j], keys[j-1]
		}
	}
	return keys
}
