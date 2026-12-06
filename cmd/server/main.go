// Command server hosts the borrow-graph checker over HTTP and serves the
// native browser editor. It executes no native code from user input: the
// only interpreter is the Go analysis of the small language.
package main

import (
	"bytes"
	"embed"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"log"
	"net"
	"net/http"
	"os"
	"time"

	"borrowgraph/internal/checker"
)

//go:embed web
var embeddedWeb embed.FS

type programPayload struct {
	Flags        []string      `json:"flags"`
	Program      []interface{} `json:"program"`
	Instructions []interface{} `json:"instructions,omitempty"`
	ProgramHash  string        `json:"programHash,omitempty"`
}

func (p programPayload) raw() checker.RawProgram {
	return checker.RawProgram{Flags: p.Flags, Program: p.Program, Instructions: p.Instructions}
}

func writeJSON(w http.ResponseWriter, status int, v interface{}) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func badRequest(w http.ResponseWriter, msg string) {
	writeJSON(w, http.StatusBadRequest, map[string]string{"error": msg})
}

func decode(w http.ResponseWriter, r *http.Request, v interface{}) error {
	body := http.MaxBytesReader(w, r.Body, 4<<20)
	data, err := io.ReadAll(body)
	if err != nil {
		return fmt.Errorf("read body: %w", err)
	}
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.DisallowUnknownFields()
	if err := dec.Decode(v); err != nil {
		return fmt.Errorf("invalid JSON: %w", err)
	}
	return nil
}

func handleCheck(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST required"})
		return
	}
	var body programPayload
	if err := decode(w, r, &body); err != nil {
		badRequest(w, err.Error())
		return
	}
	res, err := checker.Analyze(body.raw())
	if err != nil {
		badRequest(w, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func handleTrace(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST required"})
		return
	}
	var body struct {
		programPayload
		Values map[string]bool `json:"values"`
	}
	if err := decode(w, r, &body); err != nil {
		badRequest(w, err.Error())
		return
	}
	raw := body.raw()
	if body.ProgramHash != "" {
		if got := checker.ProgramHash(raw); got != body.ProgramHash {
			writeJSON(w, http.StatusConflict, map[string]string{
				"error": "stale witness: program changed since it was checked",
				"stale": "true",
			})
			return
		}
	}
	tr, err := checker.TraceFor(raw, body.Values)
	if err != nil {
		badRequest(w, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, tr)
}

func handleReplay(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "POST required"})
		return
	}
	var body struct {
		programPayload
		Values map[string]bool `json:"values"`
	}
	if err := decode(w, r, &body); err != nil {
		badRequest(w, err.Error())
		return
	}
	raw := body.raw()
	if body.ProgramHash != "" {
		if got := checker.ProgramHash(raw); got != body.ProgramHash {
			writeJSON(w, http.StatusConflict, map[string]string{
				"error": "stale witness: program changed since it was checked",
				"stale": "true",
			})
			return
		}
	}
	v, err := checker.Replay(raw, body.Values)
	if err != nil {
		badRequest(w, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"violations": v})
}

func handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]string{"status": "ok"})
}

// newMux wires the HTTP routes. Kept separate so tests can exercise the same
// handler set without opening a listener.
func newMux() (http.Handler, error) {
	sub, err := fs.Sub(embeddedWeb, "web")
	if err != nil {
		return nil, err
	}
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.FS(sub)))
	mux.HandleFunc("/api/check", handleCheck)
	mux.HandleFunc("/api/trace", handleTrace)
	mux.HandleFunc("/api/replay", handleReplay)
	mux.HandleFunc("/api/health", handleHealth)
	return mux, nil
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "listen address")
	flag.Parse()

	mux, err := newMux()
	if err != nil {
		log.Fatal(err)
	}
	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 10 * time.Second,
	}
	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "cannot listen on %s: %v\n", *addr, err)
		os.Exit(1)
	}
	fmt.Printf("borrow-graph server listening on http://%s\n", ln.Addr().String())
	if err := srv.Serve(ln); err != nil && err != http.ErrServerClosed {
		log.Fatal(err)
	}
}
