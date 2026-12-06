package service_test

import (
	"bytes"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"testing"

	"layoutlab/internal/demos"
	"layoutlab/internal/layout"
	"layoutlab/internal/service"
	"layoutlab/internal/store"
)

// newHandler drives the real service handler in-process. The service's routes
// are identical for a running binary; only the transport differs.
func newHandler(t *testing.T) (http.Handler, *store.Store) {
	t.Helper()
	st := store.New(t.TempDir())
	dir := t.TempDir()
	// A minimal static root is enough; API tests never need the browser files.
	if err := os.MkdirAll(filepath.Join(dir, "static"), 0o755); err != nil {
		t.Fatal(err)
	}
	return service.New(st, dir).Routes(), st
}

func request(t *testing.T, h http.Handler, method, path string, body any) (int, []byte) {
	t.Helper()
	var r io.Reader
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		r = bytes.NewReader(b)
	}
	req := httptest.NewRequest(method, path, r)
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	out, _ := io.ReadAll(rec.Result().Body)
	return rec.Code, out
}

func TestValidateEndpoint(t *testing.T) {
	h, _ := newHandler(t)
	status, out := request(t, h, http.MethodPost, "/api/validate", map[string]any{"layout": demos.Accent()})
	if status != http.StatusOK {
		t.Fatalf("valid layout should be 200, got %d %s", status, out)
	}
	var v layout.Validation
	if err := json.Unmarshal(out, &v); err != nil {
		t.Fatal(err)
	}
	if !v.OK {
		t.Fatalf("want OK, got %#v", v.Problems)
	}

	bad := demos.Accent()
	bad.State("root").Edges = append(bad.State("root").Edges,
		layout.Edge{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"})
	status, out = request(t, h, http.MethodPost, "/api/validate", map[string]any{"layout": bad})
	if status != http.StatusUnprocessableEntity {
		t.Fatalf("duplicate edge should be 422, got %d %s", status, out)
	}
}

func TestSimulateEndpointNormal(t *testing.T) {
	h, _ := newHandler(t)
	status, out := request(t, h, http.MethodPost, "/api/simulate", map[string]any{
		"layout": demos.Accent(),
		"ops": []layout.Op{
			{Kind: "press", Key: "acute"},
			{Kind: "press", Key: "x"},
		},
	})
	if status != http.StatusOK {
		t.Fatalf("status %d: %s", status, out)
	}
	var got struct {
		Final   layout.Session `json:"final"`
		Steps   []layout.Step  `json:"steps"`
		Preview layout.Preview `json:"preview"`
	}
	if err := json.Unmarshal(out, &got); err != nil {
		t.Fatal(err)
	}
	if got.Final.Body != "´x" {
		t.Fatalf("want body ´x, got %#v", got.Final)
	}
	if len(got.Steps) != 2 || got.Steps[1].Body != "´x" || got.Steps[1].Fallback != "´" {
		t.Fatalf("unexpected steps %#v", got.Steps)
	}
}

func TestSaveRejectsInvalidAndPreservesIdentity(t *testing.T) {
	h, st := newHandler(t)

	bad := demos.Accent()
	bad.State("root").Edges = append(bad.State("root").Edges,
		layout.Edge{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"})
	status, out := request(t, h, http.MethodPost, "/api/layouts", map[string]any{"layout": bad})
	if status != http.StatusUnprocessableEntity {
		t.Fatalf("duplicate edge save should be 422, got %d %s", status, out)
	}
	if _, err := os.Stat(filepath.Join(st.Dir, bad.ID+".json")); !os.IsNotExist(err) {
		t.Fatal("rejected layout must not be written to disk")
	}

	good := demos.Double()
	good.ID = "saved-double"
	status, out = request(t, h, http.MethodPost, "/api/layouts", map[string]any{"layout": good})
	if status != http.StatusCreated {
		t.Fatalf("valid save should be 201, got %d %s", status, out)
	}

	status, out = request(t, h, http.MethodGet, "/api/layouts/saved-double", nil)
	if status != http.StatusOK {
		t.Fatalf("reopen status %d %s", status, out)
	}
	var loaded struct {
		Layout   *layout.Layout `json:"layout"`
		StateIDs []string       `json:"stateIds"`
	}
	if err := json.Unmarshal(out, &loaded); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(layout.StateIdentities(good), loaded.StateIDs) {
		t.Fatalf("state identity changed across save/reopen: %v vs %v", layout.StateIdentities(good), loaded.StateIDs)
	}
	if !reflect.DeepEqual(layout.StateIdentities(loaded.Layout), layout.StateIdentities(good)) {
		t.Fatal("loaded state ids differ")
	}
	// Edge identities (key+layer+target+output) must also round-trip.
	for _, s := range good.States {
		var ls *layout.State
		for i := range loaded.Layout.States {
			if loaded.Layout.States[i].ID == s.ID {
				ls = &loaded.Layout.States[i]
			}
		}
		if ls == nil || !reflect.DeepEqual(s.Edges, ls.Edges) {
			t.Fatalf("state %s edges changed across save/reopen", s.ID)
		}
	}

	// Reopening must reproduce the canonical bytes exactly: no key reordering,
	// no re-numbered states, no synthesized ids.
	onDisk, err := os.ReadFile(filepath.Join(st.Dir, "saved-double.json"))
	if err != nil {
		t.Fatal(err)
	}
	canonical, err := store.Canonical(loaded.Layout)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(onDisk, canonical) {
		t.Fatalf("reopened layout is not byte-identical to what was saved")
	}
}

func TestSaveRejectsDeadCycleAndUnreachable(t *testing.T) {
	h, _ := newHandler(t)

	cycle := &layout.Layout{
		Schema: 1, ID: "cycle-demo", Name: "cycle", RootState: "root",
		Keys: []layout.Key{
			{ID: "acute", Base: "´", Shift: "´", Kind: "dead"},
			{ID: "gate", Base: "g", Shift: "G", Kind: "letter"},
		},
		States: []layout.State{
			{ID: "root", Name: "root", Kind: layout.KindRoot, Edges: []layout.Edge{
				{Key: "gate", Layer: layout.LayerBase, To: "p", Output: ""},
			}},
			{ID: "p", Name: "p", Kind: layout.KindPrefix, Edges: []layout.Edge{
				{Key: "acute", Layer: layout.LayerBase, To: "q", Output: ""},
			}},
			{ID: "q", Name: "q", Kind: layout.KindPrefix, Edges: []layout.Edge{
				{Key: "acute", Layer: layout.LayerBase, To: "p", Output: ""},
			}},
		},
	}
	status, out := request(t, h, http.MethodPost, "/api/layouts", map[string]any{"layout": cycle})
	if status != http.StatusUnprocessableEntity {
		t.Fatalf("dead cycle save should be 422, got %d %s", status, out)
	}
	var failure struct {
		Validation layout.Validation `json:"validation"`
	}
	if err := json.Unmarshal(out, &failure); err != nil {
		t.Fatal(err)
	}
	code := ""
	for _, p := range failure.Validation.Problems {
		if p.Code == "cycle-no-commit" {
			code = p.Code
		}
	}
	if code != "cycle-no-commit" {
		t.Fatalf("expected cycle-no-commit, got %#v", failure.Validation.Problems)
	}

	unreachable := demos.Accent()
	unreachable.ID = "unreachable-demo"
	unreachable.States = append(unreachable.States,
		layout.State{ID: "orphan", Name: "orphan", Kind: layout.KindPrefix, Fallback: "~",
			Edges: []layout.Edge{{Key: "a", Layer: layout.LayerBase, To: "root", Output: "ã"}}})
	status, out = request(t, h, http.MethodPost, "/api/layouts", map[string]any{"layout": unreachable})
	if status != http.StatusUnprocessableEntity {
		t.Fatalf("unreachable save should be 422, got %d %s", status, out)
	}
}

func TestPreviewEndpoint(t *testing.T) {
	h, _ := newHandler(t)
	status, out := request(t, h, http.MethodPost, "/api/preview", map[string]any{
		"layout":  demos.Double(),
		"session": layout.NewSession(),
		"op":      layout.Op{Kind: "press", Key: "acute"},
	})
	if status != http.StatusOK {
		t.Fatalf("status %d %s", status, out)
	}
	var got struct {
		Session layout.Session `json:"session"`
		Step    *layout.Step   `json:"step"`
		Preview layout.Preview `json:"preview"`
	}
	if err := json.Unmarshal(out, &got); err != nil {
		t.Fatal(err)
	}
	if got.Preview.Pending != "´" || got.Step == nil || got.Step.Body != "" {
		t.Fatalf("preview should show ´ and commit nothing: %#v", got)
	}
	if got.Session.Body != "" {
		t.Fatalf("body must stay empty, got %q", got.Session.Body)
	}
}

// TestStaticIndex proves the browser editor is served at / by the same handler.
func TestStaticIndex(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "index.html"), []byte("<!doctype html><title>editor</title>"), 0o644); err != nil {
		t.Fatal(err)
	}
	st := store.New(t.TempDir())
	h := service.New(st, root).Routes()
	status, body := request(t, h, http.MethodGet, "/", nil)
	if status != http.StatusOK {
		t.Fatalf("index status %d", status)
	}
	if !bytes.Contains(body, []byte("editor")) {
		t.Fatalf("index body = %q", body)
	}
}
