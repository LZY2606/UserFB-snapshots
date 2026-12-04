// Command componenttree runs the component navigation tree backend.
//
//	stdio mode (default): line-delimited JSON-RPC on stdin/stdout, used by
//	                     test/checks.mjs and scripting; needs no network port.
//	http mode (-http :8080): serves web/ and the same API over POST /api.
package main

import (
	"bufio"
	"encoding/json"
	"flag"
	"fmt"
	"io/fs"
	"log"
	"net/http"
	"os"

	"componenttree/internal/httpapi"
	"componenttree/internal/service"
	"componenttree/web"
)

func main() {
	addr := flag.String("http", "", "HTTP listen address, e.g. 127.0.0.1:8080 (empty = stdio mode)")
	flag.Parse()

	svc := service.New()
	if *addr == "" {
		runStdio(svc)
		return
	}
	runHTTP(svc, *addr)
}

type rpcResponse struct {
	Result any    `json:"result,omitempty"`
	Error  string `json:"error,omitempty"`
}

func runStdio(svc *service.Service) {
	in := bufio.NewScanner(os.Stdin)
	in.Buffer(make([]byte, 0, 64*1024), 8*1024*1024)
	out := json.NewEncoder(os.Stdout)
	for in.Scan() {
		line := in.Bytes()
		if len(line) == 0 {
			continue
		}
		var req service.Request
		if err := json.Unmarshal(line, &req); err != nil {
			_ = out.Encode(rpcResponse{Error: err.Error()})
			continue
		}
		result, err := svc.Dispatch(req)
		if err != nil {
			_ = out.Encode(rpcResponse{Error: err.Error()})
			continue
		}
		if result == nil {
			result = map[string]any{"ok": true}
		}
		_ = out.Encode(rpcResponse{Result: result})
	}
	if err := in.Err(); err != nil {
		fmt.Fprintln(os.Stderr, "stdin error:", err)
		os.Exit(1)
	}
}

func runHTTP(svc *service.Service, addr string) {
	sub, err := fs.Sub(web.Assets, "assets")
	if err != nil {
		log.Fatal(err)
	}
	mux := httpapi.NewMux(svc, sub)
	log.Printf("component tree listening on http://%s", addr)
	if err := http.ListenAndServe(addr, mux); err != nil {
		log.Fatal(err)
	}
}
