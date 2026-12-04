package main

import (
	"encoding/json"
	"strings"
	"testing"

	"net/http"
	"net/http/httptest"
)

// serve is a helper that drives the handler in-process without binding a
// TCP port (httptest.NewRecorder works in sandboxed CI where listen() is
// denied).
func serve(t *testing.T, h http.Handler, target string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, target, nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestManualsManifest(t *testing.T) {
	h := newHandler()

	rec := serve(t, h, "/api/manuals")
	if rec.Code != http.StatusOK {
		t.Fatalf("GET /api/manuals status = %d, want 200", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "application/json") {
		t.Fatalf("Content-Type = %q, want application/json", ct)
	}
	var got []ManualMeta
	if err := json.Unmarshal(rec.Body.Bytes(), &got); err != nil {
		t.Fatalf("decode manifest: %v", err)
	}
	if len(got) < 3 {
		t.Fatalf("manuals count = %d, want at least 3", len(got))
	}
	ids := map[string]bool{}
	for _, m := range got {
		if m.ID == "" || m.File == "" || m.Title == "" {
			t.Fatalf("incomplete manual metadata: %+v", m)
		}
		ids[m.ID] = true
	}
	for _, want := range []string{"quickstart", "accents", "reference"} {
		if !ids[want] {
			t.Errorf("manifest missing manual %q", want)
		}
	}

	rec = serve(t, h, "/api/manuals/quickstart")
	if rec.Code != http.StatusOK {
		t.Fatalf("GET /api/manuals/quickstart status = %d", rec.Code)
	}
	var meta ManualMeta
	if err := json.Unmarshal(rec.Body.Bytes(), &meta); err != nil {
		t.Fatalf("decode per-id manifest: %v", err)
	}
	if meta.ID != "quickstart" {
		t.Errorf("per-id meta id = %q, want quickstart", meta.ID)
	}

	rec = serve(t, h, "/api/manuals/nope")
	if rec.Code != http.StatusNotFound {
		t.Fatalf("unknown manual status = %d, want 404", rec.Code)
	}
}

func TestStaticShellAndAssets(t *testing.T) {
	h := newHandler()

	tests := []struct {
		path        string
		wantType    string
		wantContain string
	}{
		{"/", "text/html", "手册查找"},
		{"/app.js", "javascript", "ReaderApp"},
		{"/reader.mjs", "javascript", "createEpoch"},
		{"/search-core.mjs", "javascript", "findTokenMatches"},
		{"/dom-search.mjs", "javascript", "scanArticle"},
		{"/styles.css", "text/css", "search-hit"},
		{"/manuals/01-quickstart.html", "text/html", "跨多个行内标签"},
		{"/manuals/02-accents.html", "text/html", "潮汐重音"},
		{"/manuals/03-reference.html", "text/html", "边界换行符"},
	}
	for _, tc := range tests {
		t.Run(tc.path, func(t *testing.T) {
			rec := serve(t, h, tc.path)
			if rec.Code != http.StatusOK {
				t.Fatalf("GET %s status = %d, want 200", tc.path, rec.Code)
			}
			if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, tc.wantType) {
				t.Errorf("GET %s Content-Type = %q, want containing %q", tc.path, ct, tc.wantType)
			}
			body := rec.Body.String()
			if !strings.Contains(body, tc.wantContain) {
				t.Errorf("GET %s body missing %q", tc.path, tc.wantContain)
			}
		})
	}
}

// The shipped manual sources must stay clean: no pre-baked highlight marks.
func TestManualSourcesHaveNoHighlightMarks(t *testing.T) {
	h := newHandler()
	for _, path := range []string{
		"/manuals/01-quickstart.html",
		"/manuals/02-accents.html",
		"/manuals/03-reference.html",
	} {
		rec := serve(t, h, path)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s status = %d", path, rec.Code)
		}
		if strings.Contains(rec.Body.String(), "<mark") {
			t.Errorf("%s contains pre-baked <mark> tags; highlighting must be runtime-only", path)
		}
	}
}
