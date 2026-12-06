// Command penapp runs the handwriting pressure-configuration server:
// it persists per-device curves and thresholds in Go and serves the
// native-browser settings/editor page. No vendor SDK is involved.
package main

import (
	"embed"
	"flag"
	"io/fs"
	"log"
	"net/http"

	"penpressure/internal/config"
	"penpressure/internal/httpapi"
)

//go:embed all:web
var webFS embed.FS

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "listen address")
	dataDir := flag.String("data", "./data", "directory for the persisted config.json")
	flag.Parse()

	store, err := config.OpenStore(*dataDir)
	if err != nil {
		log.Fatalf("open config store: %v", err)
	}
	site, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("embedded web assets: %v", err)
	}
	handler := httpapi.NewServer(store, site)
	log.Printf("pen pressure app listening on http://%s (data dir: %s)", *addr, *dataDir)
	if err := http.ListenAndServe(*addr, handler); err != nil {
		log.Fatal(err)
	}
}
