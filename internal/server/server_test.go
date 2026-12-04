package server

import (
	"bytes"
	"context"
	"encoding/json"
	"io/fs"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"sync"
	"testing"
	"testing/fstest"
	"time"

	"intranet-wizard/internal/wizard"
)

func newTestServer(t *testing.T, root string, webFS fstest.MapFS) *Server {
	t.Helper()
	hub := NewHub()
	eng, err := wizard.Open(root, hub.Publish)
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	var fsys fs.FS = webFS
	return New(eng, hub, fsys)
}

func doJSON(t *testing.T, h http.Handler, method, target, body string) *httptest.ResponseRecorder {
	t.Helper()
	var req *http.Request
	if body != "" {
		req = httptest.NewRequest(method, target, strings.NewReader(body))
		req.Header.Set("Content-Type", "application/json")
	} else {
		req = httptest.NewRequest(method, target, nil)
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestAPIFullInstallOverHTTPHandlers(t *testing.T) {
	root := t.TempDir()
	web := fstest.MapFS{"web/index.html": &fstest.MapFile{Data: []byte("<title>wizard</title>")}}
	s := newTestServer(t, root, web)
	eng := s.eng
	h := SecurityHeaders(s.Handler())
	hubCh := s.hub.Subscribe()
	defer s.hub.Unsubscribe(hubCh)

	// Static UI is served from the embedded-style FS.
	rec := doJSON(t, h, "GET", "/", "")
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "wizard") {
		t.Fatalf("GET / code=%d body=%s", rec.Code, rec.Body.String())
	}
	if rec.Header().Get("X-Content-Type-Options") != "nosniff" {
		t.Fatal("security header missing")
	}

	if _, err := eng.AttachInline([]wizard.InlineStepSpec{
		{ID: "s1", Kind: wizard.KindWrite, Rel: "hello.txt", Content: "over-http"},
		{ID: "s2", Kind: wizard.KindWrite, Rel: "sub/cfg.conf", Content: "k=v\n"},
	}); err != nil {
		t.Fatal(err)
	}

	// Plan endpoint reflects classification.
	rec = doJSON(t, h, "GET", "/api/plan", "")
	if rec.Code != 200 {
		t.Fatalf("plan code=%d body=%s", rec.Code, rec.Body.String())
	}
	var planResp struct {
		OK   bool         `json:"ok"`
		Plan *wizard.Plan `json:"plan"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &planResp); err != nil || !planResp.OK || len(planResp.Plan.Steps) != 2 {
		t.Fatalf("bad plan response: %s", rec.Body.String())
	}

	// Compare before install: planned content vs missing target.
	rec = doJSON(t, h, "GET", "/api/compare?rel=hello.txt&mode=plan", "")
	if rec.Code != 200 {
		t.Fatalf("compare code=%d body=%s", rec.Code, rec.Body.String())
	}
	var cmpResp struct {
		Compare *wizard.CompareView `json:"compare"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &cmpResp); err != nil || cmpResp.Compare == nil || cmpResp.Compare.Equal {
		t.Fatalf("compare should differ for missing target: %s", rec.Body.String())
	}

	// Start install via the API (runs in a goroutine exactly like the real server).
	rec = doJSON(t, h, "POST", "/api/install", `{"delayMs":0}`)
	if rec.Code != http.StatusAccepted {
		t.Fatalf("install code=%d body=%s", rec.Code, rec.Body.String())
	}

	// Poll journal until terminal.
	deadline := time.Now().Add(20 * time.Second)
	var j *wizard.Journal
	for time.Now().Before(deadline) {
		rec = doJSON(t, h, "GET", "/api/journal", "")
		var jr struct {
			Journal *wizard.Journal `json:"journal"`
		}
		if err := json.Unmarshal(rec.Body.Bytes(), &jr); err == nil && jr.Journal != nil {
			j = jr.Journal
			if j.Status == wizard.StatusCompleted {
				break
			}
		}
		time.Sleep(20 * time.Millisecond)
	}
	if j == nil || j.Status != wizard.StatusCompleted {
		t.Fatalf("install did not complete via API; journal=%+v", j)
	}
	// Synchronize with the Run goroutine's final event-log write.
	if !waitHubType(t, hubCh, "finished", 10*time.Second) {
		t.Fatal("finished hub event not observed")
	}
	if got := string(mustReadTest(t, root+"/hello.txt")); got != "over-http" {
		t.Fatalf("hello.txt = %q", got)
	}
	if got := string(mustReadTest(t, root+"/sub/cfg.conf")); got != "k=v\n" {
		t.Fatalf("cfg = %q", got)
	}

	// Compare after install: planned vs current equal.
	rec = doJSON(t, h, "GET", "/api/compare?rel=hello.txt&mode=plan", "")
	var cmp2 struct {
		Compare *wizard.CompareView `json:"compare"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &cmp2); err != nil || !cmp2.Compare.Equal {
		t.Fatalf("compare after install should be equal: %s", rec.Body.String())
	}

	// Tree endpoint lists real files.
	rec = doJSON(t, h, "GET", "/api/tree", "")
	var tree struct {
		Tree []wizard.TreeNode `json:"tree"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &tree); err != nil || len(tree.Tree) < 2 {
		t.Fatalf("tree bad: %s", rec.Body.String())
	}

	// State reports root and summary.
	rec = doJSON(t, h, "GET", "/api/state", "")
	var st struct {
		Root    string                `json:"root"`
		Summary wizard.JournalSummary `json:"summary"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &st); err != nil || st.Root != root || st.Summary.TotalSteps != 2 {
		t.Fatalf("state bad: %s", rec.Body.String())
	}
}

func TestAPICancelAndRollbackConflictViaHTTP(t *testing.T) {
	root := t.TempDir()
	s := newTestServer(t, root, nil)
	eng := s.eng
	h := SecurityHeaders(s.Handler())
	if _, err := eng.AttachInline([]wizard.InlineStepSpec{
		{ID: "w1", Kind: wizard.KindWrite, Rel: "a.txt", Content: "v1"},
		{ID: "g1", Kind: wizard.KindGate, GateName: "http-gate"},
		{ID: "w2", Kind: wizard.KindWrite, Rel: "b.txt", Content: "v2"},
	}); err != nil {
		t.Fatal(err)
	}
	rec := doJSON(t, h, "POST", "/api/install", `{"delayMs":0}`)
	if rec.Code != 202 {
		t.Fatalf("install code=%d", rec.Code)
	}
	// Wait until the gate is waiting by polling journal step status running is
	// not enough; use the engine event hub subscription directly.
	hubCh := s.hub.Subscribe()
	defer s.hub.Unsubscribe(hubCh)
	deadline := time.Now().Add(10 * time.Second)
	var gated bool
	for time.Now().Before(deadline) && !gated {
		select {
		case ev := <-hubCh:
			if ev.Type == "gate-waiting" {
				gated = true
			}
		case <-time.After(20 * time.Millisecond):
		}
	}
	if !gated {
		t.Fatal("gate event not observed over hub")
	}
	// External modification.
	if err := writeFileTest(root+"/a.txt", "CHANGED-BY-OTHER-APP"); err != nil {
		t.Fatal(err)
	}
	rec = doJSON(t, h, "POST", "/api/cancel", "")
	if rec.Code != 200 {
		t.Fatalf("cancel code=%d body=%s", rec.Code, rec.Body.String())
	}
	// Wait for the terminal event (and its durable event-log append) instead
	// of racing the test's TempDir cleanup with the Run goroutine.
	fin := waitHubEvent(t, hubCh, func(ev wizard.Event) bool { return ev.Type == "finished" }, 20*time.Second)
	if fin.Status != wizard.StatusRollbackConflict {
		t.Fatalf("expected rollback_conflict after cancel, got %s", fin.Status)
	}
	if got := string(mustReadTest(t, root+"/a.txt")); got != "CHANGED-BY-OTHER-APP" {
		t.Fatalf("external change not preserved over HTTP flow: %q", got)
	}
	j := eng.SnapshotJournal()
	if len(j.Conflicts) != 1 {
		t.Fatalf("expected 1 conflict, got %+v", j.Conflicts)
	}
}

func waitHubType(t *testing.T, ch <-chan wizard.Event, typ string, timeout time.Duration) bool {
	t.Helper()
	return waitHubEvent(t, ch, func(ev wizard.Event) bool { return ev.Type == typ }, timeout) != nil
}

func waitHubEvent(t *testing.T, ch <-chan wizard.Event, pred func(wizard.Event) bool, timeout time.Duration) *wizard.Event {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		select {
		case ev := <-ch:
			if pred(ev) {
				return &ev
			}
		case <-time.After(20 * time.Millisecond):
		}
	}
	t.Fatal("timed out waiting for hub event")
	return nil
}

func TestAPICompareValidation(t *testing.T) {
	root := t.TempDir()
	s := newTestServer(t, root, nil)
	h := s.Handler()
	rec := doJSON(t, h, "GET", "/api/compare", "")
	if rec.Code != http.StatusNotFound {
		t.Fatalf("missing rel should 404, got %d", rec.Code)
	}
	rec = doJSON(t, h, "GET", "/api/health", "")
	if rec.Code != 200 {
		t.Fatalf("health code=%d", rec.Code)
	}
}

func TestAPIExternalEditThenRollbackKeepsChange(t *testing.T) {
	root := t.TempDir()
	s := newTestServer(t, root, nil)
	hubCh := s.hub.Subscribe()
	defer s.hub.Unsubscribe(hubCh)
	if _, err := s.eng.AttachInline([]wizard.InlineStepSpec{
		{ID: "w1", Kind: wizard.KindWrite, Rel: "keep.txt", Content: "installed"},
	}); err != nil {
		t.Fatal(err)
	}
	h := s.Handler()
	rec := doJSON(t, h, "POST", "/api/install", `{"delayMs":0}`)
	if rec.Code != 202 {
		t.Fatalf("install code=%d", rec.Code)
	}
	if ev := waitHubEvent(t, hubCh, func(ev wizard.Event) bool { return ev.Type == "finished" }, 20*time.Second); ev.Status != wizard.StatusCompleted {
		t.Fatalf("install status=%s", ev.Status)
	}

	// Simulate another program rewriting the installed target via the demo API.
	rec = doJSON(t, h, "POST", "/api/demo-external-edit", `{"content":"external bytes kept"}`)
	if rec.Code != 200 {
		t.Fatalf("external-edit code=%d body=%s", rec.Code, rec.Body.String())
	}
	if got := string(mustReadTest(t, root+"/keep.txt")); got != "external bytes kept" {
		t.Fatalf("external edit not written: %q", got)
	}

	// Manual rollback after completion must detect the divergence and keep it.
	rec = doJSON(t, h, "POST", "/api/rollback", "")
	if rec.Code != 202 {
		t.Fatalf("rollback code=%d", rec.Code)
	}
	ev := waitHubEvent(t, hubCh, func(ev wizard.Event) bool { return ev.Type == "finished" }, 20*time.Second)
	if ev.Status != wizard.StatusRollbackConflict {
		t.Fatalf("rollback status=%s", ev.Status)
	}
	if got := string(mustReadTest(t, root+"/keep.txt")); got != "external bytes kept" {
		t.Fatalf("external modification was overwritten by backup: %q", got)
	}
	j := s.eng.SnapshotJournal()
	if len(j.Conflicts) != 1 || j.Conflicts[0].Path != "keep.txt" {
		t.Fatalf("conflicts = %+v", j.Conflicts)
	}

	// Path containment is enforced for the demo edit endpoint.
	rec = doJSON(t, h, "POST", "/api/demo-external-edit", `{"rel":"../../etc/evil"}`)
	if rec.Code != http.StatusConflict {
		t.Fatalf("escape rel should be rejected, got %d", rec.Code)
	}
}

// ---------- tiny fs helpers (avoid importing os in every assertion) ----------

func mustReadTest(t *testing.T, p string) []byte {
	t.Helper()
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func writeFileTest(p, content string) error {
	return os.WriteFile(p, []byte(content), 0o644)
}

// syncRecorder is a concurrency-safe ResponseWriter + Flusher for the SSE
// handler test (the handler writes while the test inspects the buffer).
type syncRecorder struct {
	mu     sync.Mutex
	header http.Header
	buf    bytes.Buffer
	code   int
}

func (w *syncRecorder) Header() http.Header {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.header == nil {
		w.header = http.Header{}
	}
	return w.header
}

func (w *syncRecorder) Write(b []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.buf.Write(b)
}

func (w *syncRecorder) WriteHeader(code int) {
	w.mu.Lock()
	w.code = code
	w.mu.Unlock()
}

func (w *syncRecorder) Flush() { /* bytes are already captured */ }

func (w *syncRecorder) String() string {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.buf.String()
}

func TestSSEStreamsSnapshotAndLiveEvents(t *testing.T) {
	root := t.TempDir()
	s := newTestServer(t, root, nil)
	if _, err := s.eng.AttachInline([]wizard.InlineStepSpec{
		{ID: "s1", Kind: wizard.KindWrite, Rel: "x.txt", Content: "x"},
	}); err != nil {
		t.Fatal(err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	req := httptest.NewRequest(http.MethodGet, "/api/events", nil).WithContext(ctx)
	rec := &syncRecorder{}
	done := make(chan struct{})
	go func() {
		s.Handler().ServeHTTP(rec, req)
		close(done)
	}()

	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && !strings.Contains(rec.String(), `"type":"snapshot"`) {
		time.Sleep(10 * time.Millisecond)
	}
	if !strings.Contains(rec.String(), `"type":"snapshot"`) {
		t.Fatalf("snapshot event not streamed: %s", rec.String())
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/event-stream") {
		t.Fatalf("unexpected content-type %q", ct)
	}

	s.hub.Publish(wizard.Event{Type: "log", Message: "hello-sse-标记"})
	deadline = time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) && !strings.Contains(rec.String(), "hello-sse-标记") {
		time.Sleep(10 * time.Millisecond)
	}
	if !strings.Contains(rec.String(), "hello-sse-标记") {
		t.Fatalf("live event not streamed: %s", rec.String())
	}

	cancel()
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("SSE handler did not return after context cancel")
	}
}
