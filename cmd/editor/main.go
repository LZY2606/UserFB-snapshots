// Local two-view tactile shorthand editor. Usage:
//
//	go run ./cmd/editor            # serves on 127.0.0.1:8765
//	go run ./cmd/editor -addr 127.0.0.1:8765 -data ./data
package main

import (
	"flag"
	"log"
	"net/http"
	"path/filepath"

	"editor/internal/server"
	"editor/internal/store"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8765", "listen address")
	dataDir := flag.String("data", "data", "directory for saved documents")
	webDir := flag.String("web", "web", "static web directory")
	flag.Parse()

	docs, err := store.New(*dataDir)
	if err != nil {
		log.Fatalf("open document store: %v", err)
	}
	srv, err := server.New(*webDir, docs)
	if err != nil {
		log.Fatalf("build server: %v", err)
	}
	abs, _ := filepath.Abs(*webDir)
	log.Printf("course-custom tactile shorthand editor: http://%s (static: %s, data: %s)", *addr, abs, *dataDir)
	log.Printf("this encoding is course-specific; it is not a braille standard and does not call translation services")
	if err := http.ListenAndServe(*addr, srv); err != nil {
		log.Fatal(err)
	}
}
