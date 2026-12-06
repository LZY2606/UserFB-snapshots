package main

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestEmbeddedUIUsesSameMux(t *testing.T) {
	mux, err := newMux()
	if err != nil {
		t.Fatal(err)
	}
	rec := httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("GET / status %d", rec.Code)
	}
	body := rec.Body.String()
	for _, want := range []string{"programInput", "checkBtn", "diagnostics"} {
		if !strings.Contains(body, want) {
			t.Fatalf("UI is missing %q", want)
		}
	}
	rec = httptest.NewRecorder()
	mux.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/app.js", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("GET /app.js status %d", rec.Code)
	}
	js := rec.Body.String()
	for _, want := range []string{"programHash", "api/trace"} {
		if !strings.Contains(js, want) {
			t.Fatalf("client is missing %q", want)
		}
	}
}
