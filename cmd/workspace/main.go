// Command workspace serves the editable multi-monitor desktop and persists
// the workspace JSON through the Go model.
//
// It exposes no third-party dependencies: only net/http and encoding/json.
package main

import (
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"strings"

	"workspacelayout/internal/layout"
	"workspacelayout/internal/model"
	"workspacelayout/internal/scenario"
	"workspacelayout/internal/store"
)

type server struct {
	store *store.Store
	web   http.FileSystem
}

func main() {
	// Offline CLI mode keeps every behaviour checkable without a socket:
	//   wsapp cli <command>   (JSON on stdin, JSON on stdout)
	if len(os.Args) >= 3 && os.Args[1] == "cli" {
		runCLI()
		return
	}
	addr := flag.String("addr", "127.0.0.1:8765", "listen address (loopback by default)")
	data := flag.String("data", "", "workspace JSON path (default: ./workspace.json)")
	webDir := flag.String("web", "web", "directory containing index.html")
	flag.Parse()

	wsPath := *data
	if wsPath == "" {
		cwd, err := os.Getwd()
		if err != nil {
			log.Fatal(err)
		}
		wsPath = filepath.Join(cwd, "workspace.json")
	}
	if _, err := os.Stat(*webDir); err != nil {
		log.Fatalf("web directory %q not found (run from the repository root)", *webDir)
	}
	srv := &server{
		store: store.New(wsPath),
		web:   http.Dir(*webDir),
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/", srv.index)
	mux.HandleFunc("/app.js", srv.static("app.js"))
	mux.HandleFunc("/style.css", srv.static("style.css"))
	mux.HandleFunc("/api/workspace", srv.handleWorkspace)
	mux.HandleFunc("/api/layout", srv.handleLayout)
	mux.HandleFunc("/api/scenario", srv.handleScenario)
	mux.HandleFunc("/api/monitors", srv.handleMonitors)
	mux.HandleFunc("/api/windows/dock", srv.handleDock)
	mux.HandleFunc("/api/windows/undock", srv.handleUndock)
	mux.HandleFunc("/api/health", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, map[string]any{"ok": true})
	})

	log.Printf("workspace UI: http://%s/  (data: %s)", *addr, wsPath)
	log.Fatal(http.ListenAndServe(*addr, mux))
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func writeErr(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]any{"error": err.Error()})
}

func (s *server) index(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	s.static("index.html")(w, r)
}

func (s *server) static(name string) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		f, err := s.web.Open(name)
		if err != nil {
			http.NotFound(w, r)
			return
		}
		defer f.Close()
		st, err := f.Stat()
		if err != nil || st.IsDir() {
			http.NotFound(w, r)
			return
		}
		http.ServeContent(w, r, name, st.ModTime(), f.(io.ReadSeeker))
	}
}

func method(w http.ResponseWriter, r *http.Request, want string) bool {
	if r.Method != want {
		w.Header().Set("Allow", want)
		writeJSON(w, http.StatusMethodNotAllowed, map[string]any{"error": "method not allowed"})
		return false
	}
	return true
}

func decodeBody(r *http.Request, v any) error {
	dec := json.NewDecoder(io.LimitReader(r.Body, 4<<20))
	dec.DisallowUnknownFields()
	return dec.Decode(v)
}

// --- workspace persistence -------------------------------------------------

func (s *server) handleWorkspace(w http.ResponseWriter, r *http.Request) {
	switch r.Method {
	case http.MethodGet:
		doc, err := s.store.Load()
		if err != nil {
			writeErr(w, http.StatusInternalServerError, err)
			return
		}
		writeJSON(w, http.StatusOK, doc)
	case http.MethodPut, http.MethodPost:
		var doc model.Doc
		if err := decodeBody(r, &doc); err != nil {
			writeErr(w, http.StatusBadRequest, fmt.Errorf("invalid workspace JSON: %w", err))
			return
		}
		// Validate the monitor set and the state before writing.
		if _, err := layout.Restore(doc); err != nil {
			writeErr(w, http.StatusBadRequest, err)
			return
		}
		saved, err := layout.Save(doc)
		if err != nil {
			writeErr(w, http.StatusBadRequest, err)
			return
		}
		if err := s.store.Save(saved); err != nil {
			writeErr(w, http.StatusInternalServerError, err)
			return
		}
		writeJSON(w, http.StatusOK, saved)
	default:
		method(w, r, http.MethodGet)
	}
}

func parseTopology(name string) (model.MonitorSet, error) {
	switch strings.ToLower(name) {
	case "", "default", "dual":
		return scenario.DefaultTopology(), nil
	case "single":
		return scenario.SingleTopology(1), nil
	case "unplug":
		return scenario.SingleTopology(2), nil
	case "narrow":
		return scenario.NarrowTopology(), nil
	case "small":
		return scenario.SmallTopology(), nil
	default:
		return model.MonitorSet{}, fmt.Errorf("unknown topology %q", name)
	}
}

// topologyFromQuery supports explicit scale override: ?topology=single&scale=1.5
func topologyFromQuery(q map[string][]string) (model.MonitorSet, error) {
	name := first(q["topology"])
	set, err := parseTopology(name)
	if err != nil {
		return set, err
	}
	if v := first(q["scale"]); v != "" {
		scale, err := strconv.ParseFloat(v, 64)
		if err != nil || scale <= 0 {
			return set, fmt.Errorf("invalid scale %q", v)
		}
		set.Monitors[0].ScaleFactor = scale
	}
	return set.Normalized()
}

func first(vs []string) string {
	if len(vs) == 0 {
		return ""
	}
	return vs[0]
}

// retarget replaces the document's monitor set with the requested topology and
// returns a document whose monitor list matches it, without changing any
// logical rect. This is the "screen unplug/replug" primitive.
func retarget(doc model.Doc, set model.MonitorSet) model.Doc {
	doc.Monitors = append([]model.Monitor(nil), set.Monitors...)
	doc.Origins = nil
	for _, m := range set.Monitors {
		doc.Origins = append(doc.Origins, model.OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	return doc
}

func (s *server) handleLayout(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodGet) {
		return
	}
	doc, err := s.store.Load()
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err)
		return
	}
	set, err := topologyFromQuery(r.URL.Query())
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	// The saved monitor list stays authored in the file. Only the target
	// topology drives migration; logical rects are never rewritten here.
	res, err := layout.Restore(retarget(doc, set))
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, res)
}

// --- scenario / interactive helpers ---------------------------------------

// handleScenario resets the workspace file to the three-window demo and applies
// the requested topology. It also returns the freshly computed layout.
func (s *server) handleScenario(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	q := r.URL.Query()
	var req struct {
		Scenario string     `json:"scenario"`
		Doc      *model.Doc `json:"doc"`
	}
	// Body is optional; query parameters may do everything.
	if r.Body != nil {
		_ = json.NewDecoder(io.LimitReader(r.Body, 2<<20)).Decode(&req)
	}
	name := first(q["scenario"])
	if name == "" {
		name = req.Scenario
	}
	set, err := topologyFromQuery(q)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	var doc model.Doc
	switch name {
	case "", "three-window", "demo":
		doc = retarget(scenario.ThreeWindowDoc(), set)
	case "empty":
		doc = retarget(model.Doc{Schema: 1}, set)
	default:
		if req.Doc == nil {
			writeErr(w, http.StatusBadRequest, fmt.Errorf("unknown scenario %q", name))
			return
		}
		doc = retarget(*req.Doc, set)
	}
	saved, err := layout.Save(doc)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	if err := s.store.Save(saved); err != nil {
		writeErr(w, http.StatusInternalServerError, err)
		return
	}
	res, err := layout.Restore(saved)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"doc": saved, "layout": res})
}

// handleMonitors reports the attached monitors as persisted (no restore).
func (s *server) handleMonitors(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodGet) {
		return
	}
	doc, err := s.store.Load()
	if err != nil {
		writeErr(w, http.StatusInternalServerError, err)
		return
	}
	set, err := doc.MonitorSet()
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"monitors": set.View()})
}

// handleDock docks a window left/right into a group and persists.
func (s *server) handleDock(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req struct {
		Window   string `json:"window"`
		Group    string `json:"group"`
		Position string `json:"position"`
	}
	if err := decodeBody(r, &req); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	if req.Window == "" {
		writeErr(w, http.StatusBadRequest, errors.New("window is required"))
		return
	}
	if req.Position == "" {
		req.Position = "right"
	}
	doc, err := s.store.Update(func(d *model.Doc) error {
		return layout.DockWindow(d, req.Window, req.Group, req.Position)
	})
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	res, err := layout.Restore(doc)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"doc": doc, "layout": res})
}

// handleUndock restores a window's independent rect.
func (s *server) handleUndock(w http.ResponseWriter, r *http.Request) {
	if !method(w, r, http.MethodPost) {
		return
	}
	var req struct {
		Window string `json:"window"`
	}
	if err := decodeBody(r, &req); err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	doc, err := s.store.Update(func(d *model.Doc) error {
		return layout.UndockWindow(d, req.Window)
	})
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	res, err := layout.Restore(doc)
	if err != nil {
		writeErr(w, http.StatusBadRequest, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"doc": doc, "layout": res})
}
