package main

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

// End-to-end smoke over the real HTTP handler: one tab's full drill, and a
// second independent session proving per-session clocks.
func TestTwoBrowserSessionsAreIsolated(t *testing.T) {
	h := newHandler()
	mk := func() string {
		_, body := post(t, h, "/api/sessions", `{}`)
		return body["id"].(string)
	}
	a, b := mk(), mk()
	for _, id := range []string{a, b} {
		req := httptest.NewRequest(http.MethodPost, "/api/sessions/"+id+"/action", strings.NewReader(`{"action":"start"}`))
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, req)
		if rr.Code != 200 {
			t.Fatalf("start %s: %d %s", id, rr.Code, rr.Body.String())
		}
	}
	act := func(id, body string) {
		req := httptest.NewRequest(http.MethodPost, "/api/sessions/"+id+"/action", strings.NewReader(body))
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, req)
		if rr.Code != 200 {
			t.Fatalf("action %s %s: %d %s", id, body, rr.Code, rr.Body.String())
		}
	}
	act(a, `{"action":"advance","to":10}`)
	_, stA := get(t, h, "/api/sessions/"+a)
	_, stB := get(t, h, "/api/sessions/"+b)
	sa := stA["state"].(map[string]any)
	sb := stB["state"].(map[string]any)
	if sa["clock"].(float64) != 10 {
		t.Fatalf("a clock = %v", sa["clock"])
	}
	if sb["clock"].(float64) != 0 {
		t.Fatalf("b clock advanced with a: %v", sb["clock"])
	}
	if len(sb["queue"].([]any)) != len(sa["queue"].([]any))+1 {
		t.Fatalf("queues diverged unexpectedly")
	}
}
