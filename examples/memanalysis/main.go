// This example runs the manifest-driven dynamic memory-corruption analysis on
// the controlled crosscall sample shipped under samples/.
//
// Run it from the repository root:
//
//	go run ./examples/memanalysis
//
// The output is the complete JSON Report: per-call status, every executed write
// event with its actual destination, object-boundary classification and the
// provenance of its address, length and data, followed by the final object
// snapshots.
package main

import (
	"context"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"os"

	"github.com/tetratelabs/wazero/experimental/memanalysis"
)

func main() {
	binaryPath := flag.String("binary", "samples/crosscall.wasm", "path to the sample Wasm binary")
	planPath := flag.String("plan", "samples/crosscall.json", "path to the sample analysis plan JSON")
	flag.Parse()

	binaryWasm, err := os.ReadFile(*binaryPath)
	if err != nil {
		log.Fatalf("read wasm binary: %v", err)
	}
	planJSON, err := os.ReadFile(*planPath)
	if err != nil {
		log.Fatalf("read plan: %v", err)
	}
	var plan memanalysis.Plan
	if err = json.Unmarshal(planJSON, &plan); err != nil {
		log.Fatalf("decode plan: %v", err)
	}

	report, err := memanalysis.Analyze(context.Background(), binaryWasm, plan)
	if err != nil {
		log.Fatalf("analysis failed: %v", err)
	}

	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err = enc.Encode(report); err != nil {
		log.Fatalf("encode report: %v", err)
	}
	fmt.Println()
}
