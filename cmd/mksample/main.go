// Command mksample writes the bundled 20-byte firmware training sample to
// samples/firmware-sample.bin. The Go server itself uses hexedit.FirmwareSample
// as the source of truth; this file is committed so the sample can also be
// selected/uploaded manually and inspected with any hex tool.
package main

import (
	"flag"
	"log"
	"os"
	"path/filepath"

	"firmware-hex-trainer/internal/hexedit"
)

func main() {
	out := flag.String("out", filepath.Join("samples", "firmware-sample.bin"), "output path")
	flag.Parse()

	if err := os.MkdirAll(filepath.Dir(*out), 0o755); err != nil {
		log.Fatal(err)
	}
	if err := os.WriteFile(*out, hexedit.FirmwareSample(), 0o644); err != nil {
		log.Fatal(err)
	}
	log.Printf("wrote %s (%d bytes)", *out, len(hexedit.FirmwareSample()))
}
