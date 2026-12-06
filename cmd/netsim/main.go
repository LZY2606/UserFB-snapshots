package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"io/fs"
	"net"
	"net/http"
	"os"

	"netsim/internal/runtime"
	"netsim/web"
)

func main() {
	addr := flag.String("addr", "127.0.0.1:8787", "listen address (host:port)")
	staticDir := flag.String("static", "", "serve the web/ directory from this path instead of the embedded copy")
	flag.Parse()

	assets, err := staticAssets(*staticDir)
	if err != nil {
		fmt.Fprintf(os.Stderr, "assets: %v\n", err)
		os.Exit(1)
	}

	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.FS(assets)))
	mux.HandleFunc("/api/state", apiState)
	mux.HandleFunc("/api/event", apiEvent)

	ln, err := net.Listen("tcp", *addr)
	if err != nil {
		fmt.Fprintf(os.Stderr, "listen %s: %v\n", *addr, err)
		fmt.Fprintf(os.Stderr, "this host may forbid local port binding; see README.md for how to allow it\n")
		os.Exit(1)
	}
	fmt.Printf("netsim listening on http://%s\n", ln.Addr().String())
	if err := http.Serve(ln, mux); err != nil {
		fmt.Fprintf(os.Stderr, "serve: %v\n", err)
		os.Exit(1)
	}
}

// staticAssets returns web/ from disk when -static is given (handy while
// editing the UI), otherwise the embedded copy so the binary is self-contained.
func staticAssets(staticDir string) (fs.FS, error) {
	if staticDir != "" {
		return os.DirFS(staticDir), nil
	}
	return web.Dir(), nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func readJSON(r *http.Request, v any) error {
	defer r.Body.Close()
	data, err := io.ReadAll(io.LimitReader(r.Body, 4<<20))
	if err != nil {
		return err
	}
	if len(data) == 0 {
		return nil
	}
	return json.Unmarshal(data, v)
}

type stateRequest struct {
	Session string `json:"session"`
}

type eventRequest struct {
	Session string          `json:"session"`
	Event   json.RawMessage `json:"event"`
}

type stateResponse struct {
	Session string          `json:"session"`
	State   json.RawMessage `json:"state"`
}

type eventResponse struct {
	Session string          `json:"session"`
	Event   json.RawMessage `json:"event"`
	State   json.RawMessage `json:"state"`
}

func apiState(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	var req stateRequest
	if err := readJSON(r, &req); err != nil {
		writeErr(w, http.StatusBadRequest, "bad request body: "+err.Error())
		return
	}
	if req.Session == "" {
		writeErr(w, http.StatusBadRequest, "session is required")
		return
	}
	raw, err := runtime.Export(r.Context(), req.Session)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, stateResponse{Session: req.Session, State: raw})
}

func apiEvent(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		w.WriteHeader(http.StatusMethodNotAllowed)
		return
	}
	var req eventRequest
	if err := readJSON(r, &req); err != nil {
		writeErr(w, http.StatusBadRequest, "bad request body: "+err.Error())
		return
	}
	if req.Session == "" {
		writeErr(w, http.StatusBadRequest, "session is required")
		return
	}
	raw, err := runtime.Apply(r.Context(), req.Session, req.Event)
	if err != nil {
		writeErr(w, http.StatusUnprocessableEntity, err.Error())
		return
	}
	writeJSON(w, http.StatusOK, eventResponse{Session: req.Session, Event: raw, State: raw})
}

func writeErr(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, map[string]any{"error": msg})
}
