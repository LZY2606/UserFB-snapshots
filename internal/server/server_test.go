package server

import (
	"bytes"
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
	"testing/fstest"
	"time"
)

// safeRecorder is an http.ResponseWriter + Flusher safe for concurrent polling
// while an SSE handler streams into it.
type safeRecorder struct {
	mu      sync.Mutex
	header  http.Header
	code    int
	buf     bytes.Buffer
	flushed bool
}

func (r *safeRecorder) Header() http.Header {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.header == nil {
		r.header = http.Header{}
	}
	return r.header
}
func (r *safeRecorder) Write(b []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.code == 0 {
		r.code = 200
	}
	return r.buf.Write(b)
}
func (r *safeRecorder) WriteHeader(code int) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.code = code
}
func (r *safeRecorder) Flush() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.flushed = true
}
func (r *safeRecorder) body() string {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.buf.String()
}

func testWebFS() fstest.MapFS {
	return fstest.MapFS{
		"index.html":        &fstest.MapFile{Data: []byte("<html><title>MenuSim</title></html>")},
		"assets/styles.css": &fstest.MapFile{Data: []byte("body{}")},
		"document.html":     &fstest.MapFile{Data: []byte("<html>doc</html>")},
		"menu.html":         &fstest.MapFile{Data: []byte("<html>menu</html>")},
		"control.html":      &fstest.MapFile{Data: []byte("<html>control</html>")},
	}
}

func waitFor(t *testing.T, timeout time.Duration, fn func() bool, msg string) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if fn() {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatal("timeout waiting for: " + msg)
}

func postJSON(t *testing.T, h http.Handler, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var rdr *bytes.Reader
	if b, ok := body.([]byte); ok {
		rdr = bytes.NewReader(b)
	} else {
		raw, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		rdr = bytes.NewReader(raw)
	}
	req := httptest.NewRequest(http.MethodPost, target, rdr)
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func getJSON(t *testing.T, h http.Handler, target string) map[string]any {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, target, nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET %s -> %d: %s", target, rec.Code, rec.Body.String())
	}
	var out map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("json: %v body=%s", err, rec.Body.String())
	}
	return out
}

func TestStaticAndStatus(t *testing.T) {
	s := New(testWebFS())
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rec := httptest.NewRecorder()
	s.Handler().ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "MenuSim") {
		t.Fatalf("index serve code=%d body=%s", rec.Code, rec.Body.String())
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/html") {
		t.Fatalf("index content-type = %q", ct)
	}

	st := getJSON(t, s.Handler(), "/api/status")
	if st["ok"] != true {
		t.Fatalf("status = %v", st)
	}
}

func TestFrameRoutingAndChaosQueueOverSSE(t *testing.T) {
	s := New(testWebFS())

	// Open a menu SSE subscriber and a control observer.
	menuRec := &safeRecorder{}
	menuCtx, cancelMenu := context.WithCancel(context.Background())
	defer cancelMenu()
	menuReq := httptest.NewRequest(http.MethodGet, "/events?role=menu", nil).WithContext(menuCtx)
	menuDone := make(chan struct{})
	go func() { s.Handler().ServeHTTP(menuRec, menuReq); close(menuDone) }()
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(menuRec.body(), "event: hello") }, "menu hello")

	ctrlRec := &safeRecorder{}
	ctrlCtx, cancelCtrl := context.WithCancel(context.Background())
	defer cancelCtrl()
	ctrlReq := httptest.NewRequest(http.MethodGet, "/events?role=control", nil).WithContext(ctrlCtx)
	ctrlDone := make(chan struct{})
	go func() { s.Handler().ServeHTTP(ctrlRec, ctrlReq); close(ctrlDone) }()
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(ctrlRec.body(), "event: hello") }, "control hello")

	// Presence shows one menu + one control connection.
	st := getJSON(t, s.Handler(), "/api/status")
	pres := st["presence"].(map[string]any)
	if int(pres["menu"].(float64)) != 1 || int(pres["control"].(float64)) != 1 {
		t.Fatalf("presence = %v", pres)
	}

	// Hold structure packets.
	if rec := postJSON(t, s.Handler(), "/api/queue/auto", map[string]any{"auto": false}); rec.Code != 200 {
		t.Fatalf("set auto: %d %s", rec.Code, rec.Body.String())
	}

	// Document posts a delta: queued, not delivered to menu yet.
	delta := map[string]any{
		"id": "f1", "type": "delta", "from": "document", "to": "menu",
		"docId": "doc-a", "version": 2, "baseVersion": 1,
		"ops": []map[string]any{{"op": "upsert", "item": map[string]any{"id": "x"}}},
	}
	rec := postJSON(t, s.Handler(), "/api/frame", delta)
	var posted map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &posted)
	if posted["state"] != "pending" || posted["qid"] == nil {
		t.Fatalf("delta should queue pending: %s", rec.Body.String())
	}
	qid := posted["qid"].(string)
	time.Sleep(120 * time.Millisecond)
	if strings.Contains(menuRec.body(), `"version":2`) {
		t.Fatal("held delta must not reach the menu SSE stream")
	}

	// Control mirror observed the frame.
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(ctrlRec.body(), `"type":"delta"`) }, "control mirror")

	// Release the packet -> menu SSE receives the raw frame.
	if rec := postJSON(t, s.Handler(), "/api/queue/"+qid+"/release", nil); rec.Code != 200 {
		t.Fatalf("release: %d %s", rec.Code, rec.Body.String())
	}
	waitFor(t, 2*time.Second, func() bool {
		return strings.Contains(menuRec.body(), `"type":"delta"`) && strings.Contains(menuRec.body(), `"baseVersion":1`)
	}, "menu receives released delta")

	// A click routes immediately to a document subscriber; verify via a doc SSE.
	docRec := &safeRecorder{}
	docCtx, cancelDoc := context.WithCancel(context.Background())
	defer cancelDoc()
	docReq := httptest.NewRequest(http.MethodGet, "/events?role=document", nil).WithContext(docCtx)
	docDone := make(chan struct{})
	go func() { s.Handler().ServeHTTP(docRec, docReq); close(docDone) }()
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(docRec.body(), "event: hello") }, "doc hello")

	click := map[string]any{
		"id": "c1", "type": "click", "from": "menu", "to": "document",
		"docId": "doc-a", "openId": "o1", "actionId": "file.save",
	}
	if rec := postJSON(t, s.Handler(), "/api/frame", click); rec.Code != 200 {
		t.Fatalf("click post: %d", rec.Code)
	}
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(docRec.body(), `"actionId":"file.save"`) }, "document receives click")

	// Reset broadcasts to all SSE roles and clears the queue.
	if rec := postJSON(t, s.Handler(), "/api/session/reset", nil); rec.Code != 200 {
		t.Fatalf("reset: %d", rec.Code)
	}
	waitFor(t, 2*time.Second, func() bool { return strings.Contains(menuRec.body(), "event: reset") }, "menu reset event")
	q := getJSON(t, s.Handler(), "/api/queue")
	if pkts, ok := q["packets"].([]any); ok && len(pkts) != 0 {
		t.Fatalf("queue should be empty after reset, got %d", len(pkts))
	}

	cancelMenu()
	cancelCtrl()
	cancelDoc()
	select {
	case <-menuDone:
	case <-time.After(2 * time.Second):
		t.Fatal("menu SSE handler did not exit on cancel")
	}
	select {
	case <-ctrlDone:
	case <-time.After(2 * time.Second):
		t.Fatal("control SSE handler did not exit on cancel")
	}
	select {
	case <-docDone:
	case <-time.After(2 * time.Second):
		t.Fatal("document SSE handler did not exit on cancel")
	}
}

func TestInvalidRoleRejected(t *testing.T) {
	s := New(testWebFS())
	req := httptest.NewRequest(http.MethodGet, "/events?role=hacker", nil)
	rec := httptest.NewRecorder()
	s.Handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid role code = %d, want 400", rec.Code)
	}
}
