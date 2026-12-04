// Command menubridge runs the local relay + static simulator for the
// dual-face menu sync exercise. It serves the browser simulator from the
// embedded web/ directory and the JSON/SSE relay API under /api.
//
// Usage:
//
//	go run .                 # listen on 127.0.0.1:8787
//	go run . -addr 127.0.0.1:0   # ephemeral port (used by test/checks.mjs)
//
// The line "MENUBRIDGE_LISTENING http://host:port" is printed once the
// listener is ready so automated checks can discover an ephemeral port.
package main

import (
	"context"
	"embed"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"menubridge/internal/bridge"
)

//go:embed web
var webFS embed.FS

func contentType(name string) string {
	switch filepath.Ext(name) {
	case ".html":
		return "text/html; charset=utf-8"
	case ".css":
		return "text/css; charset=utf-8"
	case ".js", ".mjs":
		// ES modules require a JavaScript MIME type or browsers refuse them.
		return "text/javascript; charset=utf-8"
	case ".json":
		return "application/json; charset=utf-8"
	case ".svg":
		return "image/svg+xml"
	case ".png":
		return "image/png"
	case ".ico":
		return "image/x-icon"
	default:
		return "application/octet-stream"
	}
}

func staticHandler(sub fs.FS) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		p := r.URL.Path
		if p == "/" || p == "" {
			p = "index.html"
		}
		p = strings.TrimPrefix(p, "/")
		// fs.FS paths are slash-separated and reject ".." escapes.
		data, err := fs.ReadFile(sub, p)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", contentType(p))
		w.Header().Set("Cache-Control", "no-cache")
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write(data)
	})
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "TCP listen address")
	flag.Parse()

	api := bridge.New()
	mux := api.Routes()

	webSub, err := fs.Sub(webFS, "web")
	if err != nil {
		log.Fatalf("embedded web assets: %v", err)
	}
	mux.Handle("GET /", staticHandler(webSub))

	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "MENUBRIDGE_LISTEN_ERROR %v\n", err)
		os.Exit(1)
	}
	fmt.Printf("MENUBRIDGE_LISTENING http://%s\n", ln.Addr().String())
	log.Printf("menubridge relay listening on http://%s (Ctrl+C to stop)", ln.Addr().String())

	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
	}

	serverErr := make(chan error, 1)
	go func() {
		if err := srv.Serve(ln); err != nil && err != http.ErrServerClosed {
			serverErr <- err
		}
	}()

	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, os.Interrupt, syscall.SIGTERM)

	select {
	case err := <-serverErr:
		log.Fatalf("server: %v", err)
	case sig := <-sigCh:
		log.Printf("received %s, shutting down", sig)
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		if err := srv.Shutdown(ctx); err != nil {
			log.Printf("graceful shutdown failed: %v", err)
		}
	}
}
