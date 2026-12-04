package bridge

import (
	"context"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

func envelope(id, kind string, extra map[string]any) []byte {
	m := map[string]any{"protocol": "menu-bridge/1", "id": id, "kind": kind, "docId": "d1", "bindingEpoch": 1}
	for k, v := range extra {
		m[k] = v
	}
	b, _ := json.Marshal(m)
	return b
}

func TestHoldReleaseReorderAndDrop(t *testing.T) {
	s := New()
	if err := s.SetMode(LaneDown, ModeHold); err != nil {
		t.Fatal(err)
	}
	p1 := envelope("p1", "delta", map[string]any{"base": 1, "next": 2})
	p2 := envelope("p2", "delta", map[string]any{"base": 2, "next": 3})
	p3 := envelope("p3", "delta", map[string]any{"base": 3, "next": 4})

	for _, raw := range [][]byte{p1, p2, p3} {
		it, err := s.Ingest(LaneDown, raw)
		if err != nil {
			t.Fatal(err)
		}
		if it.Status != StatusQueued {
			t.Fatalf("held envelope should be queued, got %s", it.Status)
		}
	}

	state := s.State()
	lanes := state["lanes"].(map[string]any)
	down := lanes[LaneDown].(map[string]any)
	if got := len(down["pending"].([]*Item)); got != 3 {
		t.Fatalf("pending = %d, want 3", got)
	}

	// Operator releases p2 first: deliberate reordering.
	if _, err := s.Release(LaneDown, "p2"); err != nil {
		t.Fatal(err)
	}
	// p1 is lost.
	if _, err := s.Drop(LaneDown, "p1"); err != nil {
		t.Fatal(err)
	}
	// p3 released last (and out of chain order relative to the loss).
	if _, err := s.Release(LaneDown, "p3"); err != nil {
		t.Fatal(err)
	}

	var forwarded []string
	for _, ev := range s.Log(0) {
		if ev.Type == "forward" {
			w := ev.Data.(Wrapper)
			var env struct {
				ID string `json:"id"`
			}
			if err := json.Unmarshal(w.Envelope, &env); err != nil {
				t.Fatal(err)
			}
			forwarded = append(forwarded, env.ID)
		}
	}
	if strings.Join(forwarded, ",") != "p2,p3" {
		t.Fatalf("forward order = %v, want [p2 p3] (p1 dropped)", forwarded)
	}

	down = s.State()["lanes"].(map[string]any)[LaneDown].(map[string]any)
	if len(down["pending"].([]*Item)) != 0 {
		t.Fatal("pending should be empty after release/drop")
	}
	hist := down["history"].([]*Item)
	status := map[string]string{}
	for _, it := range hist {
		status[it.ID] = it.Status
	}
	if status["p1"] != StatusDropped || status["p2"] != StatusReleased || status["p3"] != StatusReleased {
		t.Fatalf("unexpected statuses: %v", status)
	}
}

func TestPassModeForwardsImmediatelyAndFansOut(t *testing.T) {
	s := New()
	ch := s.Hub.Subscribe()
	defer s.Hub.Unsubscribe(ch)

	it, err := s.Ingest(LaneUp, envelope("c1", "click", map[string]any{"actionId": "file.save"}))
	if err != nil {
		t.Fatal(err)
	}
	if it.Status != StatusReleased {
		t.Fatalf("pass-mode item status = %s, want released", it.Status)
	}
	select {
	case payload := <-ch:
		var w Wrapper
		if err := json.Unmarshal(payload, &w); err != nil {
			t.Fatal(err)
		}
		if w.Lane != LaneUp {
			t.Fatalf("wrapper lane = %q, want up", w.Lane)
		}
		var env map[string]any
		if err := json.Unmarshal(w.Envelope, &env); err != nil {
			t.Fatal(err)
		}
		if env["actionId"] != "file.save" {
			t.Fatalf("envelope actionId not preserved: %v", env["actionId"])
		}
	case <-time.After(time.Second):
		t.Fatal("hub did not fan out forwarded envelope")
	}
}

func TestHTTPHandlersRoundTrip(t *testing.T) {
	s := New()
	h := s.Routes()

	// health
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/api/health", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("health = %d %s", rec.Code, rec.Body.String())
	}

	// hold mode via API
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/chaos/lane/down/mode", strings.NewReader(`{"mode":"hold"}`))
	req.Header.Set("Content-Type", "application/json")
	h.ServeHTTP(rec, req)
	if rec.Code != 200 {
		t.Fatalf("mode set = %d %s", rec.Code, rec.Body.String())
	}

	// ingest through HTTP
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/ingest/down", strings.NewReader(string(envelope("q1", "delta", map[string]any{"base": 1, "next": 2}))))
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusAccepted {
		t.Fatalf("ingest = %d %s", rec.Code, rec.Body.String())
	}

	// state shows one pending
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/api/chaos/state", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 {
		t.Fatalf("state = %d", rec.Code)
	}
	var state struct {
		Lanes map[string]struct {
			Pending []*Item `json:"pending"`
		} `json:"lanes"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &state); err != nil {
		t.Fatal(err)
	}
	if len(state.Lanes[LaneDown].Pending) != 1 || state.Lanes[LaneDown].Pending[0].ID != "q1" {
		t.Fatalf("unexpected pending: %+v", state.Lanes[LaneDown].Pending)
	}

	// release by id through HTTP
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/chaos/lane/down/release/q1", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 {
		t.Fatalf("release = %d %s", rec.Code, rec.Body.String())
	}

	// releasing again -> 404
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/chaos/lane/down/release/q1", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("second release status = %d, want 404", rec.Code)
	}

	// log contains the forward
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/api/events/log", nil)
	h.ServeHTTP(rec, req)
	if !strings.Contains(rec.Body.String(), `"type":"forward"`) || !strings.Contains(rec.Body.String(), `"q1"`) {
		t.Fatalf("log missing forward/q1: %s", rec.Body.String())
	}

	// bad lane
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/chaos/lane/nope/mode", strings.NewReader(`{"mode":"hold"}`))
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("bad lane status = %d, want 400", rec.Code)
	}
}

func TestSSEStreamDeliversBroadcast(t *testing.T) {
	s := New()
	h := s.Routes()

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	req := httptest.NewRequest(http.MethodGet, "/api/events", nil).WithContext(ctx)
	rec := httptest.NewRecorder()
	done := make(chan struct{})
	go func() {
		h.ServeHTTP(rec, req)
		close(done)
	}()

	// Wait for the hello frame.
	deadline := time.Now().Add(2 * time.Second)
	for !strings.Contains(rec.Body.String(), "event: hello") && time.Now().Before(deadline) {
		time.Sleep(5 * time.Millisecond)
	}
	if !strings.Contains(rec.Body.String(), "event: hello") {
		t.Fatal("SSE hello not written")
	}

	s.Hub.Broadcast([]byte(`{"lane":"down","bridgeSeq":9,"envelope":{"id":"sse1"}}`))
	deadline = time.Now().Add(2 * time.Second)
	for !strings.Contains(rec.Body.String(), "sse1") && time.Now().Before(deadline) {
		time.Sleep(5 * time.Millisecond)
	}
	if !strings.Contains(rec.Body.String(), "sse1") {
		t.Fatalf("SSE did not deliver broadcast; body=%q", rec.Body.String())
	}
	cancel()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("SSE handler did not return after request cancel")
	}
}
