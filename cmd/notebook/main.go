// Command notebook serves the Go computation engine and the native-JS editor.
//
// Usage: go run ./cmd/notebook [-addr 127.0.0.1:8787] [-data path/to/notebook.json]
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strings"

	"notebook/internal/expr"
	"notebook/internal/notebook"
)

type server struct {
	engine *notebook.Engine
	data   string
}

func main() {
	addr := flag.String("addr", envOr("NOTEBOOK_ADDR", "127.0.0.1:8787"), "listen address")
	data := flag.String("data", envOr("NOTEBOOK_DATA", "data/notebook.json"), "notebook save file")
	flag.Parse()

	eng := notebook.NewEngine()
	if _, err := os.Stat(*data); err == nil {
		if err := eng.Load(*data); err != nil {
			// Refuse to start on a damaged save file rather than silently
			// overwriting the user's expressions and history.
			log.Fatalf("load %s: %v (fix or move the file, or start with -data elsewhere)", *data, err)
		}
		log.Printf("loaded notebook from %s", *data)
	}
	srv := &server{engine: eng, data: *data}

	mux := http.NewServeMux()
	mux.Handle("/", http.FileServer(http.Dir("web")))
	mux.HandleFunc("/api/state", srv.state)
	mux.HandleFunc("/api/cells", srv.cells)
	mux.HandleFunc("/api/cells/", srv.cell)
	mux.HandleFunc("/api/run", srv.run)
	mux.HandleFunc("/api/cancel", srv.cancel)
	mux.HandleFunc("/api/release", srv.release)
	mux.HandleFunc("/api/save", srv.save)
	mux.HandleFunc("/api/reload", srv.reload)
	mux.HandleFunc("/api/seed", srv.seed)
	mux.HandleFunc("/api/runs/", srv.runByID)
	mux.HandleFunc("/api/check", srv.check)
	mux.HandleFunc("/healthz", func(w http.ResponseWriter, r *http.Request) { fmt.Fprintln(w, "ok") })

	log.Printf("notebook listening on http://%s (data %s)", *addr, *data)
	log.Fatal(http.ListenAndServe(*addr, mux))
}

func envOr(key, def string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return def
}

func method(w http.ResponseWriter, r *http.Request, want string) bool {
	if r.Method == want {
		return true
	}
	w.Header().Set("Allow", want)
	http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
	return false
}

func writeJSON(w http.ResponseWriter, code int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func readJSON(r *http.Request, v any) error {
	defer r.Body.Close()
	dec := json.NewDecoder(http.MaxBytesReader(nil, r.Body, 1<<20))
	if err := dec.Decode(v); err != nil {
		return err
	}
	// Reject trailing garbage so malformed requests fail loudly.
	if dec.More() {
		return fmt.Errorf("unexpected trailing JSON")
	}
	return nil
}

type cellReq struct {
	Name  *string `json:"name"`
	Expr  *string `json:"expr"`
	Delay *string `json:"delay"`
	Index *int    `json:"index"`
}

func (s *server) state(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodGet) {
		return
	}
	writeJSON(w, 200, s.engine.State())
}

func (s *server) cells(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req cellReq
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	exprText, delay := "0", "0"
	if req.Expr != nil {
		exprText = *req.Expr
	}
	if req.Delay != nil {
		delay = *req.Delay
	}
	name := ""
	if req.Name != nil {
		name = *req.Name
	}
	c, err := s.engine.AddCell("", name, exprText, delay)
	if err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 201, map[string]any{"id": c.ID, "state": s.engine.State()})
}

func (s *server) cell(w http.ResponseWriter, r *http.Request) {
	rest := strings.TrimPrefix(r.URL.Path, "/api/cells/")
	parts := strings.Split(rest, "/")
	id := parts[0]
	if id == "" {
		http.NotFound(w, r)
		return
	}
	var req cellReq
	switch {
	case r.Method == http.MethodDelete && len(parts) == 1:
		if err := s.engine.RemoveCell(id); err != nil {
			writeJSON(w, 404, map[string]string{"error": err.Error()})
			return
		}
		writeJSON(w, 200, map[string]any{"state": s.engine.State()})
	case r.Method == http.MethodPatch && len(parts) == 1:
		if err := readJSON(r, &req); err != nil {
			writeJSON(w, 400, map[string]string{"error": err.Error()})
			return
		}
		if req.Name != nil {
			if err := s.engine.SetName(id, *req.Name); err != nil {
				writeJSON(w, 400, map[string]string{"error": err.Error()})
				return
			}
		}
		if req.Expr != nil {
			if err := s.engine.SetExpr(id, *req.Expr); err != nil {
				writeJSON(w, 400, map[string]string{"error": err.Error()})
				return
			}
		}
		if req.Delay != nil {
			if err := s.engine.SetDelay(id, *req.Delay); err != nil {
				writeJSON(w, 400, map[string]string{"error": err.Error()})
				return
			}
		}
		writeJSON(w, 200, map[string]any{"state": s.engine.State(), "cell": mustCell(s.engine, id)})
	case r.Method == http.MethodPost && len(parts) == 2 && parts[1] == "move":
		if err := readJSON(r, &req); err != nil || req.Index == nil {
			writeJSON(w, 400, map[string]string{"error": "index required"})
			return
		}
		if err := s.engine.Move(id, *req.Index); err != nil {
			writeJSON(w, 404, map[string]string{"error": err.Error()})
			return
		}
		writeJSON(w, 200, map[string]any{"state": s.engine.State()})
	default:
		http.NotFound(w, r)
	}
}

func mustCell(e *notebook.Engine, id string) notebook.CellView {
	cv, ok := e.Cell(id)
	if !ok {
		return notebook.CellView{ID: id}
	}
	return cv
}

type runReq struct {
	Target string `json:"target"`
}

func (s *server) run(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req runReq
	if err := readJSON(r, &req); err != nil || req.Target == "" {
		writeJSON(w, 400, map[string]string{"error": "target required"})
		return
	}
	res, runErr := s.engine.Run(req.Target)
	if runErr != nil {
		code := 409
		if runErr.Kind == "notfound" {
			code = 404
		}
		writeJSON(w, code, map[string]any{"error": runErr, "state": s.engine.State()})
		return
	}
	writeJSON(w, 200, res)
}

func (s *server) runByID(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodDelete) {
		return
	}
	id := strings.TrimPrefix(r.URL.Path, "/api/runs/")
	if id == "" {
		http.NotFound(w, r)
		return
	}
	res, err := s.engine.RemoveRun(id)
	if err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, res)
}

func (s *server) cancel(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req runReq
	if err := readJSON(r, &req); err != nil || req.Target == "" {
		writeJSON(w, 400, map[string]string{"error": "target required"})
		return
	}
	res, err := s.engine.Cancel(req.Target)
	if err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, res)
}

func (s *server) release(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req struct {
		Bucket string `json:"bucket"`
	}
	if err := readJSON(r, &req); err != nil || req.Bucket == "" {
		writeJSON(w, 400, map[string]string{"error": "bucket required"})
		return
	}
	res, err := s.engine.Release(req.Bucket)
	if err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, res)
}

func (s *server) save(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	if err := os.MkdirAll(filepath.Dir(s.data), 0o755); err != nil {
		writeJSON(w, 500, map[string]string{"error": err.Error()})
		return
	}
	if err := s.engine.Save(s.data); err != nil {
		writeJSON(w, 500, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "path": s.data})
}

// seed creates the example notebook only when no cell exists. An existing
// notebook is never touched, so reopening a saved file is not clobbered.
func (s *server) seed(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	if st := s.engine.State(); len(st.Cells) > 0 {
		writeJSON(w, 200, map[string]any{"seeded": false, "state": st})
		return
	}
	if _, err := s.engine.AddCell("a", "基数", "1", "0"); err != nil {
		writeJSON(w, 500, map[string]string{"error": err.Error()})
		return
	}
	if _, err := s.engine.AddCell("b", "合计", "a+1", "250"); err != nil {
		writeJSON(w, 500, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"seeded": true, "state": s.engine.State()})
}

func (s *server) reload(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	if _, err := os.Stat(s.data); err != nil {
		writeJSON(w, 404, map[string]string{"error": "no saved notebook at " + s.data})
		return
	}
	if err := s.engine.Load(s.data); err != nil {
		writeJSON(w, 500, map[string]string{"error": err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "state": s.engine.State()})
}

func (s *server) check(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Expr string `json:"expr"`
	}
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, 400, map[string]string{"error": err.Error()})
		return
	}
	if _, err := expr.Parse(req.Expr); err != nil {
		writeJSON(w, 200, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true})
}
