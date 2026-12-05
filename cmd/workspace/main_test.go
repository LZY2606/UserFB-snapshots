package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"workspacelayout/internal/model"
	"workspacelayout/internal/scenario"
	"workspacelayout/internal/store"
)

func newTestServer(t *testing.T) http.Handler {
	t.Helper()
	s := &server{store: store.New(t.TempDir() + "/workspace.json"), web: http.Dir("../../web")}
	mux := http.NewServeMux()
	mux.HandleFunc("/api/workspace", s.handleWorkspace)
	mux.HandleFunc("/api/layout", s.handleLayout)
	mux.HandleFunc("/api/scenario", s.handleScenario)
	mux.HandleFunc("/api/windows/undock", s.handleUndock)
	mux.HandleFunc("/api/windows/dock", s.handleDock)
	return mux
}

func do(t *testing.T, h http.Handler, method, url, body string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(method, url, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestScenarioAndLayoutOverHTTP(t *testing.T) {
	h := newTestServer(t)
	rec := do(t, h, http.MethodPost, "/api/scenario?scenario=three-window", "{}")
	if rec.Code != http.StatusOK {
		t.Fatalf("scenario status %d: %s", rec.Code, rec.Body.String())
	}
	// layout with small topology -> minima + scroll
	lrec := do(t, h, http.MethodGet, "/api/layout?topology=small", "")
	if lrec.Code != http.StatusOK {
		t.Fatalf("layout status %d: %s", lrec.Code, lrec.Body.String())
	}
	var out struct {
		Groups []struct {
			ScrollX  bool `json:"scroll_x"`
			Children map[string]struct {
				W float64 `json:"w"`
			} `json:"children"`
		} `json:"groups"`
	}
	if err := json.NewDecoder(lrec.Body).Decode(&out); err != nil {
		t.Fatal(err)
	}
	if len(out.Groups) != 1 || !out.Groups[0].ScrollX {
		t.Fatalf("expected one scrolling group, got %+v", out.Groups)
	}
	for id, ch := range out.Groups[0].Children {
		if ch.W < 250 {
			t.Fatalf("%s width %v below minimum", id, ch.W)
		}
	}
}

func TestUndockOverHTTP(t *testing.T) {
	h := newTestServer(t)
	do(t, h, http.MethodPost, "/api/scenario?scenario=three-window", "{}")
	rec := do(t, h, http.MethodPost, "/api/windows/undock", `{"window":"w-layers"}`)
	if rec.Code != http.StatusOK {
		t.Fatalf("undock status %d: %s", rec.Code, rec.Body.String())
	}
	var out struct {
		Doc struct {
			Windows []struct {
				ID    string          `json:"id"`
				Group string          `json:"group_id"`
				Float json.RawMessage `json:"float"`
			} `json:"windows"`
		} `json:"doc"`
	}
	if err := json.NewDecoder(rec.Body).Decode(&out); err != nil {
		t.Fatal(err)
	}
	for _, w := range out.Doc.Windows {
		if w.ID == "w-layers" {
			if w.Group != "" {
				t.Fatal("window still has group_id")
			}
			if len(w.Float) == 0 || string(w.Float) == "null" {
				t.Fatal("window lost its float rect")
			}
		}
	}
}

func TestDockOverHTTP(t *testing.T) {
	h := newTestServer(t)
	do(t, h, http.MethodPost, "/api/scenario?scenario=three-window", "{}")
	// Undock then re-dock the palette left of the existing group.
	do(t, h, http.MethodPost, "/api/windows/undock", `{"window":"w-canvas"}`)
	rec := do(t, h, http.MethodPost, "/api/windows/dock", `{"window":"w-palette","group":"g-main","position":"left"}`)
	if rec.Code != http.StatusOK {
		t.Fatalf("dock status %d: %s", rec.Code, rec.Body.String())
	}
	var out struct {
		Doc struct {
			Groups []struct {
				WindowIDs []string `json:"window_ids"`
			} `json:"groups"`
		} `json:"doc"`
	}
	if err := json.NewDecoder(rec.Body).Decode(&out); err != nil {
		t.Fatal(err)
	}
	if len(out.Doc.Groups) != 1 || len(out.Doc.Groups[0].WindowIDs) != 3 {
		t.Fatalf("expected one 3-window group, got %+v", out.Doc.Groups)
	}
	if out.Doc.Groups[0].WindowIDs[0] != "w-palette" {
		t.Fatalf("dock-left did not put palette first: %v", out.Doc.Groups[0].WindowIDs)
	}
}

func TestSaveIsLogical(t *testing.T) {
	h := newTestServer(t)
	doc := scenario.ThreeWindowDoc()
	set := scenario.DefaultTopology()
	doc.Monitors = set.Monitors
	for _, m := range set.Monitors {
		doc.Origins = append(doc.Origins, model.OriginEntry{ID: m.ID, Point: set.Origins[m.ID]})
	}
	b, _ := json.Marshal(doc)
	rec := do(t, h, http.MethodPut, "/api/workspace", string(b))
	if rec.Code != http.StatusOK {
		t.Fatalf("save status %d: %s", rec.Code, rec.Body.String())
	}
	var got model.Doc
	if err := json.NewDecoder(rec.Body).Decode(&got); err != nil {
		t.Fatal(err)
	}
	pal := *got.Windows[3].Float
	if pal.W != 360 {
		t.Fatalf("saved width %v, want logical 360", pal.W)
	}
	// A scale change must not rewrite it.
	for i := range got.Monitors {
		if got.Monitors[i].ID == "m1" {
			got.Monitors[i].ScaleFactor = 2
		}
	}
	b2, _ := json.Marshal(got)
	rec2 := do(t, h, http.MethodPut, "/api/workspace", string(b2))
	if rec2.Code != http.StatusOK {
		t.Fatalf("second save status %d: %s", rec2.Code, rec2.Body.String())
	}
	var got2 model.Doc
	if err := json.NewDecoder(rec2.Body).Decode(&got2); err != nil {
		t.Fatal(err)
	}
	got2Pal := *got2.Windows[3].Float
	if got2Pal != pal {
		t.Fatalf("logical rect drifted after scale change: %+v -> %+v", pal, got2Pal)
	}
}
