package main

import (
	"flag"
	"fmt"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"syscall"
	"time"

	"offlineexport/internal/app"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:0", "listen address; port 0 picks a free port")
	socket := flag.String("socket", "", "listen on a unix socket instead of TCP (used by tests in sandboxes without port binding)")
	dataDir := flag.String("data", "", "data directory (default: a fresh directory under TMPDIR)")
	portFile := flag.String("port-file", "", "write the bound address to this file")
	flag.Parse()

	dir := *dataDir
	if dir == "" {
		var err error
		parent := os.Getenv("TMPDIR")
		if parent == "" {
			parent = os.TempDir()
		}
		dir, err = os.MkdirTemp(parent, "offline-export-")
		if err != nil {
			log.Fatal(err)
		}
	}
	srv, err := app.NewServer(dir)
	if err != nil {
		log.Fatalf("start: %v", err)
	}
	var ln net.Listener
	if *socket != "" {
		_ = os.Remove(*socket)
		ln, err = net.Listen("unix", *socket)
		if err != nil {
			log.Fatalf("listen unix: %v", err)
		}
	} else {
		ln, err = net.Listen("tcp", *addr)
		if err != nil {
			log.Fatalf("listen: %v", err)
		}
	}
	actual := "http://" + ln.Addr().String()
	if *socket != "" {
		actual = "unix://" + *socket
	}
	if *portFile != "" {
		if err := os.WriteFile(*portFile, []byte(actual), 0o644); err != nil {
			log.Fatalf("port-file: %v", err)
		}
	}
	fmt.Printf("LISTENING %s data=%s\n", actual, dir)
	httpSrv := &http.Server{Handler: srv.Handler(), ReadHeaderTimeout: 10 * time.Second}
	go func() {
		ch := make(chan os.Signal, 1)
		signal.Notify(ch, os.Interrupt, syscall.SIGTERM)
		<-ch
		httpSrv.Close()
	}()
	if err := httpSrv.Serve(ln); err != nil && err != http.ErrServerClosed {
		log.Fatal(err)
	}
}
