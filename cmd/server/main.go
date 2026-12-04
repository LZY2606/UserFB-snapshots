// Command server runs the local one-time-credential demo HTTP service with an
// embedded browser UI. It talks to no external system: credentials, the effect
// ledger and logs all live in process memory.
//
// Default mode uses the real wall clock. Pass -controlled to drive a fake
// clock and pause points from the admin panel for deterministic demos.
package main

import (
	"embed"
	"encoding/json"
	"flag"
	"io/fs"
	"net/http"
	"os"
	"time"

	"onetimecred/internal/credstore"
)

//go:embed web
var webFS embed.FS

type server struct {
	store      *credstore.Store
	controlled bool
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "listen address")
	controlled := flag.Bool("controlled", false, "use a controllable fake clock and demo pause points")
	ttl := flag.Duration("ttl", 30*time.Second, "reservation time-to-live")
	flag.Parse()

	logger := newSafeLogger(os.Stderr)
	var store *credstore.Store
	if *controlled {
		store, _ = credstore.NewControlled(*ttl, 0, time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC))
	} else {
		store = credstore.New(credstore.RealClock(), credstore.NewGates(), *ttl, 0, logger)
	}
	srv := &server{store: store, controlled: *controlled}
	mux := srv.mux()

	logger.Log("server.start", map[string]any{
		"addr": *addr, "controlled": *controlled, "ttl_seconds": int(ttl.Seconds()),
	})
	if err := http.ListenAndServe(*addr, mux); err != nil {
		logger.Log("server.exit", map[string]any{"error": err.Error()})
		os.Exit(1)
	}
}

func (s *server) mux() *http.ServeMux {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/healthz", s.healthz)
	mux.HandleFunc("POST /api/admin/issue", s.issue)
	mux.HandleFunc("POST /api/reserve", s.reserve)
	mux.HandleFunc("POST /api/commit", s.commit)
	mux.HandleFunc("POST /api/admin/revoke", s.revoke)
	mux.HandleFunc("GET /api/admin/snapshot", s.snapshot)
	mux.HandleFunc("POST /api/admin/gate/hold", s.gateHold)
	mux.HandleFunc("POST /api/admin/gate/release", s.gateRelease)
	mux.HandleFunc("POST /api/admin/clock/advance", s.clockAdvance)

	webRoot, err := fs.Sub(webFS, "web")
	if err != nil {
		panic(err)
	}
	mux.Handle("GET /", http.FileServerFS(webRoot))
	return mux
}

func (s *server) healthz(w http.ResponseWriter, _ *http.Request) {
	mode := "wall-clock"
	if s.controlled {
		mode = "controlled"
	}
	writeJSON(w, http.StatusOK, map[string]any{"status": "ok", "mode": mode, "controlled": s.controlled})
}

type issueReq struct {
	Action   string `json:"action"`
	Resource string `json:"resource"`
}

func (s *server) issue(w http.ResponseWriter, r *http.Request) {
	var in issueReq
	if !decode(w, r, &in) {
		return
	}
	res, err := s.store.Issue(in.Action, in.Resource)
	if err != nil {
		writeAPIError(w, err)
		return
	}
	// The raw token appears in this one issuance response only; it is never
	// logged and never stored server-side.
	writeJSON(w, http.StatusCreated, res)
}

type reserveReq struct {
	Token             string `json:"token"`
	Action            string `json:"action"`
	Resource          string `json:"resource"`
	RequestID         string `json:"requestId"`
	SimulateLostReply bool   `json:"simulateLostReply"`
}

func (s *server) reserve(w http.ResponseWriter, r *http.Request) {
	var in reserveReq
	if !decode(w, r, &in) {
		return
	}
	view, apierr := s.store.Reserve(in.Token, in.Action, in.Resource, in.RequestID)
	if apierr != nil {
		writeAPIError(w, apierr)
		return
	}
	if in.SimulateLostReply {
		dropResponse(w)
		return
	}
	writeJSON(w, http.StatusOK, view)
}

type commitReq struct {
	Token             string `json:"token"`
	RequestID         string `json:"requestId"`
	SimulateLostReply bool   `json:"simulateLostReply"`
}

func (s *server) commit(w http.ResponseWriter, r *http.Request) {
	var in commitReq
	if !decode(w, r, &in) {
		return
	}
	result, apierr := s.store.Commit(in.Token, in.RequestID)
	if apierr != nil {
		writeAPIError(w, apierr)
		return
	}
	if in.SimulateLostReply {
		dropResponse(w)
		return
	}
	writeJSON(w, http.StatusOK, result)
}

type revokeReq struct {
	CredentialID string `json:"credentialId"`
	Reason       string `json:"reason"`
}

func (s *server) revoke(w http.ResponseWriter, r *http.Request) {
	var in revokeReq
	if !decode(w, r, &in) {
		return
	}
	view, apierr := s.store.Revoke(in.CredentialID, in.Reason)
	if apierr != nil {
		writeAPIError(w, apierr)
		return
	}
	writeJSON(w, http.StatusOK, view)
}

func (s *server) snapshot(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, s.store.Snapshot())
}

type gateReq struct {
	Gate string `json:"gate"`
}

func (s *server) gateHold(w http.ResponseWriter, r *http.Request) {
	var in gateReq
	if !decode(w, r, &in) {
		return
	}
	s.store.HoldGate(in.Gate)
	writeJSON(w, http.StatusOK, map[string]any{"gate": in.Gate, "held": true})
}

func (s *server) gateRelease(w http.ResponseWriter, r *http.Request) {
	var in gateReq
	if !decode(w, r, &in) {
		return
	}
	s.store.ReleaseGate(in.Gate)
	writeJSON(w, http.StatusOK, map[string]any{"gate": in.Gate, "released": true})
}

type advanceReq struct {
	Millis int64 `json:"millis"`
}

func (s *server) clockAdvance(w http.ResponseWriter, r *http.Request) {
	var in advanceReq
	if !decode(w, r, &in) {
		return
	}
	now, apierr := s.store.Advance(time.Duration(in.Millis) * time.Millisecond)
	if apierr != nil {
		writeAPIError(w, apierr)
		return
	}
	writeJSON(w, http.StatusOK, map[string]string{"now": now})
}

func decode(w http.ResponseWriter, r *http.Request, dst any) bool {
	dec := json.NewDecoder(r.Body)
	if err := dec.Decode(dst); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{
			"code": credstore.CodeBadRequest, "message": "request body must be valid json",
		})
		return false
	}
	return true
}

func writeAPIError(w http.ResponseWriter, err error) {
	apierr, ok := err.(*credstore.APIError)
	if !ok {
		apierr = &credstore.APIError{Code: "internal_error", Message: "internal error"}
	}
	writeJSON(w, credstore.HTTPStatus(apierr.Code), apierr)
}

func writeJSON(w http.ResponseWriter, status int, body any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(body)
}

// dropResponse simulates a lost network reply: the server has fully executed
// the request, but the TCP connection is closed without an HTTP response.
func dropResponse(w http.ResponseWriter) {
	hj, ok := w.(http.Hijacker)
	if !ok {
		return
	}
	conn, _, err := hj.Hijack()
	if err != nil {
		return
	}
	_ = conn.Close()
}
