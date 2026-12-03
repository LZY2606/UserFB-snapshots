// Command server serves the browser UI for the one-way key chain teaching
// demo using only the Go standard library. The UI never displays derived key
// bytes or unauthenticated plaintext: it shows counts, indices and digests.
package main

import (
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"path/filepath"
	"sync"

	"keychaindemo/internal/app"
	"keychaindemo/internal/chain"
	"keychaindemo/internal/store"
)

//go:embed static/*
var staticFS embed.FS

type channelMaterial struct {
	ChannelIDHex string `json:"channelIDHex"`
	RootKeyHex   string `json:"rootKeyHex"`
	Purpose      string `json:"purpose"`
}

// session is the single in-process experiment the browser drives.
type session struct {
	mu        sync.Mutex
	mat       channelMaterial
	channelID []byte
	rootKey   []byte
	store     *store.Store
	receiver  *app.Receiver
	sender    *chain.Sender
}

func newSession(matPath, statePath string) (*session, error) {
	raw, err := os.ReadFile(matPath)
	if err != nil {
		return nil, err
	}
	var mat channelMaterial
	if err := json.Unmarshal(raw, &mat); err != nil {
		return nil, err
	}
	channelID, err := hex.DecodeString(mat.ChannelIDHex)
	if err != nil {
		return nil, err
	}
	rootKey, err := hex.DecodeString(mat.RootKeyHex)
	if err != nil {
		return nil, err
	}
	s := &session{
		mat:       mat,
		channelID: channelID,
		rootKey:   rootKey,
		store:     store.New(statePath),
	}
	if err := s.bootstrap(); err != nil {
		return nil, err
	}
	return s, nil
}

func (s *session) bootstrap() error {
	recv, err := app.NewReceiver(s.channelID, s.rootKey, s.store)
	if err != nil {
		return err
	}
	s.receiver = recv
	s.sender, err = chain.NewSender(s.channelID, s.rootKey)
	return err
}

func writeJSON(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	enc := json.NewEncoder(w)
	enc.SetIndent("", "  ")
	if err := enc.Encode(v); err != nil {
		log.Printf("write json: %v", err)
	}
}

func readJSON(r *http.Request, v any) error {
	dec := json.NewDecoder(http.MaxBytesReader(nil, r.Body, 1<<20))
	return dec.Decode(v)
}

func (s *session) handleMaterial(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, map[string]any{
		"channel_id_hex": s.mat.ChannelIDHex,
		"root_key_hex":   s.mat.RootKeyHex,
		"purpose":        s.mat.Purpose,
		"capacity":       chain.MaxSkipped,
	})
}

func (s *session) handleReset(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := os.Remove(s.store.Path()); err != nil && !os.IsNotExist(err) {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.store = store.New(s.store.Path())
	if err := s.bootstrap(); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	writeJSON(w, map[string]any{"ok": true, "status": s.receiver.Status()})
}

func (s *session) handleStatus(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, map[string]any{
		"ok":                 true,
		"receiver":           s.receiver.Status(),
		"sender_next_index":  s.sender.NextIndex(),
		"sender_saved_count": s.sender.SavedCount(),
		"failures_armed":     s.receiver.Store().FailuresArmed(),
	})
}

type sendRequest struct {
	ID            string `json:"id"`
	PlaintextUTF8 string `json:"plaintext_utf8"`
}

func (s *session) handleSend(w http.ResponseWriter, r *http.Request) {
	var req sendRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	raw, index, err := s.sender.Seal(req.ID, []byte(req.PlaintextUTF8))
	if err != nil {
		writeJSON(w, map[string]any{"ok": false, "code": "index_reuse_forbidden", "error": err.Error()})
		return
	}
	writeJSON(w, map[string]any{
		"ok": true, "index": index, "frame_hex": hex.EncodeToString(raw),
		"frame_sha256": digestHex(raw), "sender_next_index": s.sender.NextIndex(),
	})
}

type idRequest struct {
	ID string `json:"id"`
}

func (s *session) handleRetry(w http.ResponseWriter, r *http.Request) {
	var req idRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	raw, err := s.sender.Retry(req.ID)
	if err != nil {
		writeJSON(w, map[string]any{"ok": false, "code": "unknown_message", "error": err.Error()})
		return
	}
	index, _ := s.sender.IndexOf(req.ID)
	writeJSON(w, map[string]any{
		"ok": true, "retry": true, "index": index,
		"frame_hex": hex.EncodeToString(raw), "frame_sha256": digestHex(raw),
	})
}

type frameRequest struct {
	FrameHex string `json:"frame_hex"`
	Index    uint64 `json:"index"`
}

func (s *session) handleReceive(w http.ResponseWriter, r *http.Request) {
	var req frameRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	raw, err := hex.DecodeString(req.FrameHex)
	if err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, s.receiver.Receive(raw))
}

func (s *session) handleTamper(w http.ResponseWriter, r *http.Request) {
	var req frameRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	raw, err := hex.DecodeString(req.FrameHex)
	if err != nil || len(raw) == 0 {
		writeJSON(w, map[string]any{"ok": false, "error": "invalid frame"})
		return
	}
	raw[len(raw)-1] ^= 0x01 // flip one GCM tag byte; header stays intact
	writeJSON(w, map[string]any{
		"ok": true, "tampered": true,
		"frame_hex": hex.EncodeToString(raw), "frame_sha256": digestHex(raw),
	})
}

func (s *session) handleForge(w http.ResponseWriter, r *http.Request) {
	var req frameRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	// Deterministic garbage body: syntactically a frame, never authentic.
	body := make([]byte, chain.GCMTagSize)
	for i := range body {
		body[i] = byte((req.Index + uint64(i)) % 251)
	}
	raw := chain.MarshalFrame(s.channelID, req.Index, body)
	writeJSON(w, map[string]any{
		"ok": true, "forged": true, "index": req.Index,
		"frame_hex": hex.EncodeToString(raw), "frame_sha256": digestHex(raw),
	})
}

type armRequest struct {
	N int `json:"n"`
}

func (s *session) handleArmFail(w http.ResponseWriter, r *http.Request) {
	var req armRequest
	if err := readJSON(r, &req); err != nil {
		writeJSON(w, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.receiver.Store().ArmFailures(req.N)
	writeJSON(w, map[string]any{"ok": true, "failures_armed": s.receiver.Store().FailuresArmed()})
}

func digestHex(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// buildHandler wires every HTTP route onto a session. It is split out of main
// so the handler stack can be exercised without binding a real port.
func buildHandler(sess *session) http.Handler {
	mux := http.NewServeMux()
	mux.Handle("GET /static/", http.FileServerFS(staticFS))
	mux.HandleFunc("GET /", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		page, err := staticFS.ReadFile("static/index.html")
		if err != nil {
			http.Error(w, err.Error(), http.StatusInternalServerError)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Write(page)
	})
	mux.HandleFunc("GET /api/material", sess.handleMaterial)
	mux.HandleFunc("POST /api/reset", sess.handleReset)
	mux.HandleFunc("GET /api/status", sess.handleStatus)
	mux.HandleFunc("POST /api/send", sess.handleSend)
	mux.HandleFunc("POST /api/retry", sess.handleRetry)
	mux.HandleFunc("POST /api/receive", sess.handleReceive)
	mux.HandleFunc("POST /api/tamper", sess.handleTamper)
	mux.HandleFunc("POST /api/forge", sess.handleForge)
	mux.HandleFunc("POST /api/arm-fail", sess.handleArmFail)
	return mux
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "listen address")
	statePath := flag.String("state", filepath.Join("data", "receiver-state.json"), "receiver state file")
	matPath := flag.String("channel", filepath.Join("materials", "channel.json"), "sample channel material")
	flag.Parse()

	sess, err := newSession(*matPath, *statePath)
	if err != nil {
		log.Fatalf("session init: %v", err)
	}

	fmt.Printf("one-way key chain teaching demo: http://%s/\n", *addr)
	fmt.Println("press Ctrl-C to stop")
	if err := http.ListenAndServe(*addr, buildHandler(sess)); err != nil {
		log.Fatal(err)
	}
}
