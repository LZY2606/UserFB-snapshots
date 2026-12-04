// Package httpapi exposes the rule-review application over a local HTTP
// API plus a static JavaScript page. All analysis endpoints are
// stateless: the browser sends the spec under review, so an invalid draft
// can never overwrite the packaged published table.
package httpapi

import (
	"encoding/json"
	"net/http"
	"strings"

	"ruleserver/internal/engine"
	"ruleserver/internal/enumerate"
	"ruleserver/internal/spec"
)

// NewHandler builds the application handler. published is the table
// loaded from the packaged JSON; staticDir holds the browser assets.
func NewHandler(published *engine.RawSpec, staticDir string) http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/spec", func(w http.ResponseWriter, r *http.Request) {
		writeJSON(w, http.StatusOK, published)
	})

	mux.HandleFunc("POST /api/validate", func(w http.ResponseWriter, r *http.Request) {
		raw, err := decodeSpec(r)
		if err != nil {
			writeJSON(w, http.StatusBadRequest, map[string]any{"valid": false, "errors": []string{err.Error()}})
			return
		}
		if _, err := engine.Build(raw); err != nil {
			writeJSON(w, http.StatusOK, map[string]any{"valid": false, "errors": []string{err.Error()}})
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"valid": true})
	})

	mux.HandleFunc("POST /api/analyze", func(w http.ResponseWriter, r *http.Request) {
		raw, err := decodeSpec(r)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		s, err := engine.Build(raw)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, http.StatusOK, s.Analyze())
	})

	mux.HandleFunc("POST /api/partial", func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			Spec    engine.RawSpec      `json:"spec"`
			Partial engine.PartialInput `json:"partial"`
		}
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		s, err := engine.Build(&body.Spec)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		res, err := s.AnalyzePartial(body.Partial)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, http.StatusOK, res)
	})

	mux.HandleFunc("POST /api/match", func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			Spec   engine.RawSpec `json:"spec"`
			Config engine.Config  `json:"config"`
		}
		if err := json.NewDecoder(r.Body).Decode(&body); err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		s, err := engine.Build(&body.Spec)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		ids, err := s.Matches(body.Config)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, http.StatusOK, map[string]any{"rowIds": ids})
	})

	mux.HandleFunc("POST /api/enumerate", func(w http.ResponseWriter, r *http.Request) {
		raw, err := decodeSpec(r)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		res, err := enumerate.Check(raw)
		if err != nil {
			writeError(w, http.StatusBadRequest, err)
			return
		}
		writeJSON(w, http.StatusOK, res)
	})

	// Static browser assets (index.html, app.js, app.css, examples.json).
	mux.Handle("GET /", http.FileServer(http.Dir(staticDir)))
	return mux
}

func decodeSpec(r *http.Request) (*engine.RawSpec, error) {
	var raw engine.RawSpec
	if err := json.NewDecoder(r.Body).Decode(&raw); err != nil {
		return nil, err
	}
	return &raw, nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}

func writeError(w http.ResponseWriter, status int, err error) {
	msg := err.Error()
	msg = strings.ReplaceAll(msg, "\n", " ")
	writeJSON(w, status, map[string]any{"error": msg})
}

// LoadPublished reads the packaged table used as the published baseline.
func LoadPublished(path string) (*engine.RawSpec, error) {
	return spec.LoadFile(path)
}
