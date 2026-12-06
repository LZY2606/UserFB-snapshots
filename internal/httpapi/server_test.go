package httpapi

import (
	"bytes"
	"encoding/json"
	"io/fs"
	"net/http"
	"net/http/httptest"
	"testing"
	"testing/fstest"

	"penpressure/internal/config"
	"penpressure/internal/pressure"
)

func testServer(t *testing.T) (*Server, *config.Store) {
	t.Helper()
	store, err := config.OpenStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	web := fstest.MapFS{"index.html": &fstest.MapFile{Data: []byte("<!doctype html>")}}
	var _ fs.FS = web
	return NewServer(store, web), store
}

func mapPoint() pressure.Curve {
	return pressure.Curve{
		{In: 0, Out: 0},
		{In: 0.5, Out: 0.2},
		{In: 1, Out: 1},
	}
}

func badPoint() pressure.Curve {
	// Inputs 0.5 then 0.4: not strictly increasing.
	return pressure.Curve{
		{In: 0, Out: 0},
		{In: 0.5, Out: 0.9},
		{In: 0.4, Out: 1},
		{In: 1, Out: 1},
	}
}

func do(t *testing.T, h http.Handler, method, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var buf bytes.Buffer
	if body != nil {
		if err := json.NewEncoder(&buf).Encode(body); err != nil {
			t.Fatal(err)
		}
	}
	req := httptest.NewRequest(method, target, &buf)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestSaveAndFetchLifecycle(t *testing.T) {
	srv, _ := testServer(t)
	payload := config.SaveRequest{
		ExpectedVersion: 0,
		Curve:           mapPoint(),
		Press:           0.2,
		Release:         0.1,
	}
	rec := do(t, srv, http.MethodPost, "/api/devices/pen-a/config", payload)
	if rec.Code != http.StatusCreated {
		t.Fatalf("create = %d body=%s", rec.Code, rec.Body.String())
	}
	var created config.DeviceConfig
	if err := json.Unmarshal(rec.Body.Bytes(), &created); err != nil {
		t.Fatal(err)
	}
	if created.Version != 1 || created.DeviceID != "pen-a" {
		t.Fatalf("unexpected created config %+v", created)
	}

	rec = do(t, srv, http.MethodGet, "/api/devices/pen-a", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("latest = %d", rec.Code)
	}
	rec = do(t, srv, http.MethodGet, "/api/devices/pen-a/versions/1", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("versioned fetch = %d", rec.Code)
	}
	rec = do(t, srv, http.MethodGet, "/api/devices/unknown", nil)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("missing device = %d, want 404", rec.Code)
	}
	// FileServer redirects /index.html -> /; the site root serves it directly.
	if rec := do(t, srv, http.MethodGet, "/", nil); rec.Code != http.StatusOK {
		t.Fatalf("static asset = %d", rec.Code)
	}
}

func TestAPIRejectsInvalidAndStale(t *testing.T) {
	srv, _ := testServer(t)
	// Invalid curve: must be rejected before anything is published.
	bad := config.SaveRequest{
		ExpectedVersion: 0,
		Curve:           badPoint(),
		Press:           0.2,
		Release:         0.1,
	}
	if rec := do(t, srv, http.MethodPost, "/api/devices/pen-a/config", bad); rec.Code != http.StatusBadRequest {
		t.Fatalf("invalid curve = %d, want 400", rec.Code)
	}
	good := config.SaveRequest{ExpectedVersion: 0, Curve: mapPoint(), Press: 0.2, Release: 0.1}
	if rec := do(t, srv, http.MethodPost, "/api/devices/pen-a/config", good); rec.Code != http.StatusCreated {
		t.Fatalf("first save = %d", rec.Code)
	}
	good.ExpectedVersion = 1
	good.Press = 0.3
	if rec := do(t, srv, http.MethodPost, "/api/devices/pen-a/config", good); rec.Code != http.StatusCreated {
		t.Fatalf("second save = %d", rec.Code)
	}
	// Out-of-order response still based on version 1: 409, never overwrite.
	stale := good
	stale.Press = 0.9
	if rec := do(t, srv, http.MethodPost, "/api/devices/pen-a/config", stale); rec.Code != http.StatusConflict {
		t.Fatalf("stale save = %d, want 409", rec.Code)
	}
	rec := do(t, srv, http.MethodGet, "/api/devices/pen-a", nil)
	var latest config.DeviceConfig
	_ = json.Unmarshal(rec.Body.Bytes(), &latest)
	if latest.Version != 2 || latest.Press != 0.3 {
		t.Fatalf("stale response overwrote current config: %+v", latest)
	}
}
