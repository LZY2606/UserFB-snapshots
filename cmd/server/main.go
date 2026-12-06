// Command server runs the local layout editor: a Go validation/simulation API
// plus a static browser UI. Nothing here installs or edits an OS keyboard.
package main

import (
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"time"

	"layoutlab/internal/service"
	"layoutlab/internal/store"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "local address to listen on")
	web := flag.String("web", "web", "directory with the browser editor")
	data := flag.String("data", "data", "directory where saved layouts are stored")
	flag.Parse()

	if _, err := net.ResolveTCPAddr("tcp", *addr); err != nil {
		log.Fatalf("invalid -addr %q: %v", *addr, err)
	}
	if _, err := os.Stat(*web); err != nil {
		log.Fatalf("web directory %q not found: %v", *web, err)
	}

	st := store.New(*data)
	srv := service.New(st, *web)
	httpServer := &http.Server{
		Addr:              *addr,
		Handler:           srv.Routes(),
		ReadHeaderTimeout: 5 * time.Second,
	}

	fmt.Printf("layoutlab editor: http://%s/\n", *addr)
	fmt.Printf("saved layouts:    %s\n", *data)
	if err := httpServer.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		log.Fatal(err)
	}
}
