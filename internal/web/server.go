// Package web exposes the construction engine over a local HTTP API and
// serves the native-JavaScript single page.
package web

import (
	"embed"
	"encoding/json"
	"io/fs"
	"net/http"

	"lralr/internal/grammar"
	"lralr/internal/lr"
	"lralr/internal/parser"
)

//go:embed assets
var assets embed.FS

// ParseRequest is the body of POST /api/parse.
type ParseRequest struct {
	Grammar     grammar.Input       `json:"grammar"`
	Tokens      []string            `json:"tokens"`
	Table       string              `json:"table"`
	Resolutions []parser.Resolution `json:"resolutions"`
}

// ParseResponse bundles the table construction with the replay.
type ParseResponse struct {
	Analysis *lr.Analysis  `json:"analysis"`
	Trace    *parser.Trace `json:"trace"`
}

func writeError(w http.ResponseWriter, status int, err error) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]string{"error": err.Error()})
}

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	_ = json.NewEncoder(w).Encode(v)
}

// Analyze runs validation plus LR(1)/LALR construction for one grammar.
func Analyze(in grammar.Input) (*lr.Analysis, error) {
	g, err := grammar.Build(in)
	if err != nil {
		return nil, err
	}
	return lr.Build(g)
}

// Parse builds the tables and runs one replay.
func Parse(req ParseRequest) (*ParseResponse, error) {
	an, err := Analyze(req.Grammar)
	if err != nil {
		return nil, err
	}
	if an.Incomplete {
		// Replay against a truncated collection would be meaningless; the
		// contract forbids claiming conflict-freedom in that situation.
		return &ParseResponse{Analysis: an}, nil
	}
	eng, err := parser.NewEngine(an, req.Table)
	if err != nil {
		return nil, err
	}
	eng.SetResolutions(req.Resolutions)
	valid := map[string]bool{}
	for _, t := range req.Grammar.Terminals {
		valid[t] = true
	}
	trace := eng.Run(req.Tokens, valid)
	trace.Resolutions = append([]parser.Resolution(nil), req.Resolutions...)
	return &ParseResponse{Analysis: an, Trace: trace}, nil
}

// NewMux wires the API and the embedded static page.
func NewMux() *http.ServeMux {
	mux := http.NewServeMux()
	mux.HandleFunc("POST /api/analyze", func(w http.ResponseWriter, r *http.Request) {
		var in grammar.Input
		if err := json.NewDecoder(r.Body).Decode(&in); err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		an, err := Analyze(in)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, an)
	})
	mux.HandleFunc("POST /api/parse", func(w http.ResponseWriter, r *http.Request) {
		var req ParseRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		if req.Table == "" {
			req.Table = "lr1"
		}
		resp, err := Parse(req)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, resp)
	})
	sub, err := fs.Sub(assets, "assets")
	if err != nil {
		panic(err)
	}
	mux.Handle("GET /", http.FileServerFS(sub))
	return mux
}
