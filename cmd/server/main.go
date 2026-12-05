// Command server starts the local drag-session service and serves the
// two-window browser application.
package main

import (
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"strconv"
	"time"

	"crosswindowdrop/internal/app"
	"crosswindowdrop/internal/httpapi"
)

func main() {
	addr := flag.String("addr", envOr("ADDR", "127.0.0.1:7331"), "listen address; use :0 for an ephemeral port")
	bytes := flag.Int("bytes", envInt("DND_BYTES", 4<<10), "generated export payload size in bytes")
	delay := flag.Duration("delay", envDuration("DND_GENERATION_DELAY", 900*time.Millisecond), "simulated export generation cost")
	chunks := flag.Int("chunks", envInt("DND_CHUNKS", 6), "cancel checkpoints inside simulated work")
	flag.Parse()

	store := app.New(app.Options{Bytes: *bytes, GenerationDelay: *delay, Chunks: *chunks})
	srv := httpapi.New(store)

	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		log.Fatalf("listen %s: %v", *addr, err)
	}
	url := "http://" + ln.Addr().String()
	fmt.Printf("DRAG_SERVER_LISTENING %s\n", url)
	fmt.Printf("Open %s in two windows or use the desktop demo.\n", url)
	log.Printf("serving on %s", url)
	if err := http.Serve(ln, srv.Mux); err != nil {
		log.Fatal(err)
	}
}

func envOr(key, def string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return def
}

func envInt(key string, def int) int {
	if v := os.Getenv(key); v != "" {
		if n, err := strconv.Atoi(v); err == nil {
			return n
		}
	}
	return def
}

func envDuration(key string, def time.Duration) time.Duration {
	if v := os.Getenv(key); v != "" {
		if d, err := time.ParseDuration(v); err == nil {
			return d
		}
	}
	return def
}
