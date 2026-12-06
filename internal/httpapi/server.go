// Package httpapi exposes the pressure configuration store over HTTP and
// serves the native-browser front end. It only uses the standard library.
package httpapi

import (
	"encoding/json"
	"errors"
	"io/fs"
	"net/http"
	"strconv"
	"strings"

	"penpressure/internal/config"
)

// Server wires the store to HTTP handlers.
type Server struct {
	store *config.Store
	web   fs.FS
	mux   *http.ServeMux
}

// NewServer builds the handler tree. webFS is the embedded static site root.
func NewServer(store *config.Store, webFS fs.FS) *Server {
	s := &Server{store: store, web: webFS, mux: http.NewServeMux()}
	s.mux.HandleFunc("GET /api/devices", s.listDevices)
	s.mux.HandleFunc("GET /api/devices/{id}", s.latestConfig)
	s.mux.HandleFunc("GET /api/devices/{id}/history", s.deviceHistory)
	s.mux.HandleFunc("GET /api/devices/{id}/versions/{version}", s.versionedConfig)
	s.mux.HandleFunc("POST /api/devices/{id}/config", s.saveConfig)
	s.mux.Handle("GET /", http.FileServerFS(webFS))
	return s
}

// ServeHTTP makes Server an http.Handler.
func (s *Server) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	s.mux.ServeHTTP(w, r)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]string{"error": err.Error()})
}

func (s *Server) listDevices(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"devices": s.store.Devices()})
}

func (s *Server) latestConfig(w http.ResponseWriter, r *http.Request) {
	cfg, err := s.store.Latest(r.PathValue("id"))
	if errors.Is(err, config.ErrNoSuchDevice) {
		writeError(w, http.StatusNotFound, err)
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, cfg)
}

func (s *Server) deviceHistory(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"deviceId": r.PathValue("id"),
		"versions": s.store.History(r.PathValue("id")),
	})
}

func (s *Server) versionedConfig(w http.ResponseWriter, r *http.Request) {
	version, err := strconv.ParseInt(r.PathValue("version"), 10, 64)
	if err != nil {
		writeError(w, http.StatusBadRequest, errors.New("version must be an integer"))
		return
	}
	cfg, err := s.store.Version(r.PathValue("id"), version)
	if errors.Is(err, config.ErrNoSuchDevice) {
		writeError(w, http.StatusNotFound, err)
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, err)
		return
	}
	writeJSON(w, http.StatusOK, cfg)
}

func (s *Server) saveConfig(w http.ResponseWriter, r *http.Request) {
	var req config.SaveRequest
	if err := json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<20)).Decode(&req); err != nil {
		writeError(w, http.StatusBadRequest, errors.New("request body must be valid JSON: "+err.Error()))
		return
	}
	// The path is authoritative for the device id; it is an explicit string,
	// never inferred from a browser fingerprint.
	req.DeviceID = r.PathValue("id")
	if strings.TrimSpace(req.DeviceID) == "" {
		writeError(w, http.StatusBadRequest, config.ErrDeviceID)
		return
	}
	cfg, err := s.store.Save(req)
	switch {
	case errors.Is(err, config.ErrConflict):
		writeError(w, http.StatusConflict, err)
	case err != nil:
		writeError(w, http.StatusBadRequest, err)
	default:
		writeJSON(w, http.StatusCreated, cfg)
	}
}
