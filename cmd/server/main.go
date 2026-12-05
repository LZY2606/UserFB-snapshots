// Command server serves the workbook engine and the native-JS browser UI.
package main

import (
	"encoding/json"
	"flag"
	"log"
	"net/http"
	"os"
	"path/filepath"

	"spreadsheet/internal/sheet"
)

type server struct {
	engine *sheet.Engine
	webDir string
	sample string
}

type apiResponse struct {
	Outcome *sheet.ActionOutcome `json:"outcome,omitempty"`
	State   *sheet.State         `json:"state,omitempty"`
	Inputs  map[string]string    `json:"inputs,omitempty"`
	Error   string               `json:"error,omitempty"`
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func (s *server) withState(w http.ResponseWriter, out sheet.ActionOutcome) {
	st := s.engine.State()
	writeJSON(w, http.StatusOK, apiResponse{Outcome: &out, State: &st})
}

func (s *server) loadSample() error {
	raw, err := os.ReadFile(s.sample)
	if err != nil {
		return err
	}
	var doc struct {
		Cells map[string]string `json:"cells"`
	}
	if err := json.Unmarshal(raw, &doc); err != nil {
		return err
	}
	return s.engine.LoadInputs(doc.Cells)
}

func (s *server) handleAPI(w http.ResponseWriter, r *http.Request) {
	switch r.URL.Path {
	case "/api/state":
		writeJSON(w, http.StatusOK, apiResponse{State: ptr(s.engine.State())})
	case "/api/reset":
		if r.Method != http.MethodPost {
			writeJSON(w, http.StatusMethodNotAllowed, apiResponse{Error: "POST required"})
			return
		}
		if err := s.engine.LoadInputs(map[string]string{}); err != nil {
			writeJSON(w, http.StatusInternalServerError, apiResponse{Error: err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, apiResponse{State: ptr(s.engine.State())})
	case "/api/sample":
		if err := s.loadSample(); err != nil {
			writeJSON(w, http.StatusInternalServerError, apiResponse{Error: err.Error()})
			return
		}
		writeJSON(w, http.StatusOK, apiResponse{State: ptr(s.engine.State())})
	case "/api/set", "/api/clear", "/api/move", "/api/undo", "/api/redo":
		if r.Method != http.MethodPost {
			writeJSON(w, http.StatusMethodNotAllowed, apiResponse{Error: "POST required"})
			return
		}
		var body struct {
			Addr string `json:"addr"`
			From string `json:"from"`
			To   string `json:"to"`
			Text string `json:"text"`
		}
		if r.Body != nil {
			_ = json.NewDecoder(r.Body).Decode(&body)
		}
		var out sheet.ActionOutcome
		switch r.URL.Path {
		case "/api/set":
			out = s.engine.SetCell(body.Addr, body.Text)
		case "/api/clear":
			out = s.engine.ClearCell(body.Addr)
		case "/api/move":
			out = s.engine.MoveCell(body.From, body.To)
		case "/api/undo":
			out = s.engine.Undo()
		case "/api/redo":
			out = s.engine.Redo()
		}
		s.withState(w, out)
	default:
		writeJSON(w, http.StatusNotFound, apiResponse{Error: "unknown API path"})
	}
}

func ptr[T any](v T) *T { return &v }

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "listen address")
	webDir := flag.String("web", "web", "directory containing static UI files")
	sample := flag.String("sample", filepath.Join("sample", "workbook.json"), "sample workbook JSON")
	flag.Parse()

	srv := &server{engine: sheet.New(40, 26), webDir: *webDir, sample: *sample}
	if err := srv.loadSample(); err != nil {
		log.Printf("sample workbook not loaded: %v", err)
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/api/", srv.handleAPI)
	fs := http.FileServer(http.Dir(*webDir))
	mux.Handle("/", fs)

	log.Printf("spreadsheet UI: http://%s/", *addr)
	if err := http.ListenAndServe(*addr, mux); err != nil {
		log.Fatal(err)
	}
}
