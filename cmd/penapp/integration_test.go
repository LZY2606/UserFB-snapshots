package main

import (
	"bytes"
	"encoding/json"
	"io/fs"
	"net/http"
	"net/http/httptest"
	"testing"

	"penpressure/internal/config"
	"penpressure/internal/httpapi"
	"penpressure/internal/pressure"
)

// Full production wiring exercised in-process (no socket): real embedded
// assets + real file-backed store + real HTTP handlers.
func TestEndToEndInProcess(t *testing.T) {
	site, err := fs.Sub(webFS, "web")
	if err != nil {
		t.Fatal(err)
	}
	store, err := config.OpenStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	handler := httpapi.NewServer(store, site)

	// 1. Publish version 1 for an explicit device id.
	body := config.SaveRequest{
		ExpectedVersion: 0,
		Curve:           mapPointForE2E(),
		Press:           0.2,
		Release:         0.1,
	}
	var buf bytes.Buffer
	_ = json.NewEncoder(&buf).Encode(body)
	req := httptest.NewRequest(http.MethodPost, "/api/devices/stylus-pro-1/config", &buf)
	rec := httptest.NewRecorder()
	handler.ServeHTTP(rec, req)
	if rec.Code != http.StatusCreated {
		t.Fatalf("publish v1 = %d: %s", rec.Code, rec.Body.String())
	}
	var v1 config.DeviceConfig
	if err := json.Unmarshal(rec.Body.Bytes(), &v1); err != nil {
		t.Fatal(err)
	}
	if v1.Version != 1 {
		t.Fatalf("version = %d, want 1", v1.Version)
	}

	// 2. A stale save carrying the old base version must be rejected.
	stale := body
	stale.ExpectedVersion = 1
	stale.Press = 0.9
	buf.Reset()
	_ = json.NewEncoder(&buf).Encode(stale)
	// First make v2 the current version.
	good := body
	good.ExpectedVersion = 1
	good.Press = 0.3
	buf2, _ := json.Marshal(good)
	rec2 := httptest.NewRecorder()
	handler.ServeHTTP(rec2, httptest.NewRequest(http.MethodPost, "/api/devices/stylus-pro-1/config", bytes.NewReader(buf2)))
	if rec2.Code != http.StatusCreated {
		t.Fatalf("publish v2 = %d", rec2.Code)
	}
	rec3 := httptest.NewRecorder()
	handler.ServeHTTP(rec3, httptest.NewRequest(http.MethodPost, "/api/devices/stylus-pro-1/config", bytes.NewReader(mustJSON(t, stale))))
	if rec3.Code != http.StatusConflict {
		t.Fatalf("stale save = %d, want 409", rec3.Code)
	}

	// 3. Version 1 remains fetchable forever (in-flight strokes pin it).
	rec4 := httptest.NewRecorder()
	handler.ServeHTTP(rec4, httptest.NewRequest(http.MethodGet, "/api/devices/stylus-pro-1/versions/1", nil))
	if rec4.Code != http.StatusOK {
		t.Fatalf("fetch pinned v1 = %d", rec4.Code)
	}
	var pinned config.DeviceConfig
	_ = json.Unmarshal(rec4.Body.Bytes(), &pinned)
	if pinned.Press != 0.2 {
		t.Fatalf("pinned v1 mutated: %+v", pinned)
	}

	// 4. The browser page and its ES modules are served from the embed.
	for _, target := range []string{"/", "/js/app.mjs", "/js/curve.mjs", "/css/app.css"} {
		rec := httptest.NewRecorder()
		handler.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, target, nil))
		if rec.Code != http.StatusOK {
			t.Fatalf("asset %s = %d", target, rec.Code)
		}
	}
}

func mustJSON(t *testing.T, v any) []byte {
	t.Helper()
	b, err := json.Marshal(v)
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func mapPointForE2E() pressure.Curve {
	return pressure.Curve{
		{In: 0, Out: 0},
		{In: 0.5, Out: 0.2},
		{In: 1, Out: 1},
	}
}
