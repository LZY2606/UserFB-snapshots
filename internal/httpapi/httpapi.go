// Package httpapi exposes the same Service API over HTTP without the main
// package owning the mux, so handlers can be exercised with httptest in an
// environment where real port binding is unavailable.
package httpapi

import (
	"encoding/json"
	"io/fs"
	"net/http"

	"componenttree/internal/service"
)

type rpcResponse struct {
	Result any    `json:"result,omitempty"`
	Error  string `json:"error,omitempty"`
}

// NewMux wires POST /api to the service and serves the embedded web assets.
func NewMux(svc *service.Service, assets fs.FS) http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/api", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		if r.Method != http.MethodPost {
			w.WriteHeader(http.StatusMethodNotAllowed)
			_ = json.NewEncoder(w).Encode(rpcResponse{Error: "POST only"})
			return
		}
		var req service.Request
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			w.WriteHeader(http.StatusBadRequest)
			_ = json.NewEncoder(w).Encode(rpcResponse{Error: err.Error()})
			return
		}
		result, err := svc.Dispatch(req)
		if err != nil {
			w.WriteHeader(http.StatusBadRequest)
			_ = json.NewEncoder(w).Encode(rpcResponse{Error: err.Error()})
			return
		}
		if result == nil {
			result = map[string]any{"ok": true}
		}
		_ = json.NewEncoder(w).Encode(rpcResponse{Result: result})
	})
	mux.Handle("/", http.FileServer(http.FS(assets)))
	return mux
}
