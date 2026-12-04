// Command boolmod runs either the HTTP editor server or a stdin/stdout JSON
// CLI that exercises the same core implementation. No external services are
// contacted and no third-party packages are used.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"net/http"
	"os"

	"boolmod/internal/core"
	"boolmod/internal/server"
	"boolmod/internal/validate"
)

func main() {
	if len(os.Args) > 1 && os.Args[1] == "cli" {
		runCLI(os.Args[2:])
		return
	}
	runServe(os.Args[1:])
}

func newSeededStore() *core.Store {
	s := core.NewStore()
	if err := core.SeedInto(s); err != nil {
		fmt.Fprintln(os.Stderr, "seed failed:", err)
		os.Exit(1)
	}
	return s
}

func runServe(args []string) {
	fs := flag.NewFlagSet("serve", flag.ExitOnError)
	addr := fs.String("addr", "127.0.0.1:8080", "HTTP listen address")
	_ = fs.Parse(args)
	srv := server.New(newSeededStore())
	fmt.Fprintf(os.Stderr, "boolmod editor on http://%s (Ctrl-C to stop)\n", *addr)
	if err := http.ListenAndServe(*addr, srv.Handler()); err != nil {
		fmt.Fprintln(os.Stderr, "server error:", err)
		os.Exit(1)
	}
}

// CLI protocol: stdin is one JSON object or an array of objects. Each request
// may carry an "id" that is echoed in the response. Responses are written as
// one JSON array on stdout.
func runCLI(args []string) {
	fs := flag.NewFlagSet("cli", flag.ExitOnError)
	_ = fs.Parse(args)
	store := newSeededStore()

	raw, err := io.ReadAll(os.Stdin)
	if err != nil {
		fatal(err)
	}
	var reqs []map[string]any
	trimmed := trimSpace(raw)
	if len(trimmed) == 0 {
		fatal(fmt.Errorf("stdin 为空"))
	}
	if trimmed[0] == '[' {
		if err := json.Unmarshal(trimmed, &reqs); err != nil {
			fatal(err)
		}
	} else {
		var one map[string]any
		if err := json.Unmarshal(trimmed, &one); err != nil {
			fatal(err)
		}
		reqs = []map[string]any{one}
	}

	resps := make([]map[string]any, 0, len(reqs))
	for _, req := range reqs {
		id := req["id"]
		data, err := server.Dispatch(store, req)
		resp := map[string]any{"id": id}
		if err != nil {
			resp["ok"] = false
			if ve, ok := err.(*validate.Error); ok {
				resp["error"] = ve
			} else {
				resp["error"] = map[string]string{"message": err.Error()}
			}
		} else {
			resp["ok"] = true
			resp["data"] = data
		}
		resps = append(resps, resp)
	}
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(resps); err != nil {
		fatal(err)
	}
}

func trimSpace(b []byte) []byte {
	start, end := 0, len(b)
	for start < end && isSpace(b[start]) {
		start++
	}
	for end > start && isSpace(b[end-1]) {
		end--
	}
	return b[start:end]
}

func isSpace(c byte) bool { return c == ' ' || c == '\t' || c == '\n' || c == '\r' }

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "boolmod cli:", err)
	os.Exit(1)
}
