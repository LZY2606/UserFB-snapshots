package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"firmware-hex-trainer/internal/hexedit"
)

func newTestApp(t *testing.T) *App {
	t.Helper()
	store, err := hexedit.NewStore(t.TempDir())
	if err != nil {
		t.Fatal(err)
	}
	return &App{store: store, web: webAssets}
}

func doJSON(t *testing.T, h http.Handler, method, target string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var r *http.Request
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		r = httptest.NewRequest(method, target, bytes.NewReader(b))
		r.Header.Set("Content-Type", "application/json")
	} else {
		r = httptest.NewRequest(method, target, nil)
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, r)
	return rec
}

func doRaw(t *testing.T, h http.Handler, method, target string, body []byte, ctype string) *httptest.ResponseRecorder {
	t.Helper()
	r := httptest.NewRequest(method, target, bytes.NewReader(body))
	if ctype != "" {
		r.Header.Set("Content-Type", ctype)
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, r)
	return rec
}

func decodeBody(t *testing.T, rec *httptest.ResponseRecorder, dst any) {
	t.Helper()
	if err := json.Unmarshal(rec.Body.Bytes(), dst); err != nil {
		t.Fatalf("decode status=%d: %v (body=%s)", rec.Code, err, rec.Body.String())
	}
}

func TestHealthAndStaticAssets(t *testing.T) {
	app := newTestApp(t)
	h := app.Handler()

	rec := doJSON(t, h, "GET", "/api/health", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("health status = %d", rec.Code)
	}
	var health map[string]any
	decodeBody(t, rec, &health)
	if health["maxFileSize"] != float64(hexedit.MaxFileSize) {
		t.Fatalf("maxFileSize = %v", health["maxFileSize"])
	}
	if !strings.Contains(rec.Header().Get("Content-Security-Policy"), "script-src 'self'") {
		t.Fatalf("CSP missing script-src self: %q", rec.Header().Get("Content-Security-Policy"))
	}

	for _, p := range []string{"/", "/app.js", "/core.js", "/styles.css"} {
		rec := doJSON(t, h, "GET", p, nil)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s -> %d", p, rec.Code)
		}
	}
	js := doJSON(t, h, "GET", "/core.js", nil)
	if ct := js.Header().Get("Content-Type"); !strings.Contains(ct, "javascript") {
		t.Fatalf("core.js Content-Type = %q", ct)
	}
	html := doJSON(t, h, "GET", "/", nil)
	if !strings.Contains(html.Body.String(), "固件二进制编辑训练台") {
		t.Fatal("index.html missing title content")
	}
}

func TestAPICasesFromMaterials(t *testing.T) {
	app := newTestApp(t)
	h := app.Handler()

	// normal: upload "12" (one byte 0x12).
	rec := doRaw(t, h, "POST", "/api/sessions?name=normal.bin", []byte{0x12}, "application/octet-stream")
	if rec.Code != http.StatusCreated {
		t.Fatalf("create: %d %s", rec.Code, rec.Body.String())
	}
	var sess sessionDTO
	decodeBody(t, rec, &sess)
	if sess.Size != 1 || sess.ID == "" {
		t.Fatalf("session = %+v", sess)
	}

	// The first nibble is a UI-only preview; no byte endpoint is called. The
	// saved work.bin must remain 12 and the undo depth stays zero.
	workPath := filepath.Join(app.store.DataDir(), "sessions", sess.ID, "work.bin")
	saved, err := os.ReadFile(workPath)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(saved, []byte{0x12}) {
		t.Fatalf("work.bin = %x", saved)
	}
	rec = doJSON(t, h, "GET", `/api/sessions/`+sess.ID+"/undo", nil)
	var depth map[string]int
	decodeBody(t, rec, &depth)
	if depth["depth"] != 0 {
		t.Fatalf("undo depth = %d", depth["depth"])
	}

	// counterexample: caret at 1 (EOF), overwrite A then B -> one byte AB append.
	rec = doJSON(t, h, "POST", `/api/sessions/`+sess.ID+"/byte", map[string]any{
		"offset": 1, "value": 0xAB, "mode": "overwrite",
		"selBefore": map[string]int{"start": 1, "end": 1},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("byte commit: %d %s", rec.Code, rec.Body.String())
	}
	var mut mutationResponse
	decodeBody(t, rec, &mut)
	if mut.Size != 2 || mut.Op == nil || !mut.Op.Appended {
		t.Fatalf("mutation = %+v", mut)
	}
	saved, _ = os.ReadFile(workPath)
	if !bytes.Equal(saved, []byte{0x12, 0xAB}) {
		t.Fatalf("after commit work.bin = %x, want 12ab", saved)
	}

	// Exactly one undo restores 12 and the pre-op selection {1,1}.
	rec = doJSON(t, h, "POST", `/api/sessions/`+sess.ID+"/undo", map[string]any{})
	if rec.Code != http.StatusOK {
		t.Fatalf("undo: %d %s", rec.Code, rec.Body.String())
	}
	decodeBody(t, rec, &mut)
	if mut.Size != 1 || mut.Op == nil {
		t.Fatalf("undo response = %+v", mut)
	}
	if mut.Op.SelBefore != (hexedit.Selection{Start: 1, End: 1}) {
		t.Fatalf("selBefore = %+v", mut.Op.SelBefore)
	}
	saved, _ = os.ReadFile(workPath)
	if !bytes.Equal(saved, []byte{0x12}) {
		t.Fatalf("after undo work.bin = %x, want 12", saved)
	}

	// recovery: fresh session 00 11 22 33, delete [1,3).
	rec = doRaw(t, h, "POST", "/api/sessions?name=recovery.bin",
		[]byte{0x00, 0x11, 0x22, 0x33}, "application/octet-stream")
	decodeBody(t, rec, &sess)
	rec = doJSON(t, h, "POST", `/api/sessions/`+sess.ID+"/delete", map[string]any{
		"start": 1, "end": 3, "selBefore": map[string]int{"start": 1, "end": 3},
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("delete: %d %s", rec.Code, rec.Body.String())
	}
	decodeBody(t, rec, &mut)
	if mut.Size != 2 || mut.Op.SelAfter != (hexedit.Selection{Start: 1, End: 1}) {
		t.Fatalf("delete mutation = %+v", mut)
	}
	workPath = filepath.Join(app.store.DataDir(), "sessions", sess.ID, "work.bin")
	saved, _ = os.ReadFile(workPath)
	if !bytes.Equal(saved, []byte{0x00, 0x33}) {
		t.Fatalf("after delete work.bin = %x, want 0033", saved)
	}

	// Rows API and download must agree with the saved bytes.
	rec = doJSON(t, h, "GET", `/api/sessions/`+sess.ID+"/rows?start=0&count=16", nil)
	var rows rowsResponse
	decodeBody(t, rec, &rows)
	if len(rows.Rows) != 1 || !equalInts(rows.Rows[0].Bytes, []int{0, 0x33}) {
		t.Fatalf("rows = %+v", rows.Rows)
	}
	rec = doJSON(t, h, "GET", `/api/sessions/`+sess.ID+"/download", nil)
	if rec.Code != http.StatusOK || !bytes.Equal(rec.Body.Bytes(), []byte{0x00, 0x33}) {
		t.Fatalf("download = %d %x", rec.Code, rec.Body.Bytes())
	}
	disp := rec.Header().Get("Content-Disposition")
	if !strings.Contains(disp, "recovery.bin") {
		t.Fatalf("content-disposition = %q", disp)
	}

	// Undo the delete: bytes and original range selection return.
	rec = doJSON(t, h, "POST", `/api/sessions/`+sess.ID+"/undo", map[string]any{})
	decodeBody(t, rec, &mut)
	if mut.Size != 4 || mut.Op.SelBefore != (hexedit.Selection{Start: 1, End: 3}) {
		t.Fatalf("recovery undo = %+v", mut)
	}
	saved, _ = os.ReadFile(workPath)
	if !bytes.Equal(saved, []byte{0x00, 0x11, 0x22, 0x33}) {
		t.Fatalf("after recovery undo work.bin = %x", saved)
	}
}

func TestSampleEndpointShape(t *testing.T) {
	app := newTestApp(t)
	h := app.Handler()

	rec := doJSON(t, h, "POST", "/api/sessions/sample", map[string]any{"kind": "firmware"})
	if rec.Code != http.StatusCreated {
		t.Fatalf("sample: %d %s", rec.Code, rec.Body.String())
	}
	var sess sessionDTO
	decodeBody(t, rec, &sess)
	if sess.Size != 20 {
		t.Fatalf("firmware sample size = %d", sess.Size)
	}
	rec = doJSON(t, h, "GET", `/api/sessions/`+sess.ID+"/rows?start=0&count=2", nil)
	var rows rowsResponse
	decodeBody(t, rec, &rows)
	if rows.TotalRows != 2 || len(rows.Rows[1].Bytes) != 4 {
		t.Fatalf("sample rows total=%d last=%+v", rows.TotalRows, rows.Rows)
	}
	wantFirst := []int{0x00, 0x7F, 0x80, 0xFF, 'F', 'I', 'R', 'M', 'W', 'A', 'R', 'E', '-', 'V', '1', '.'}
	if !equalInts(rows.Rows[0].Bytes, wantFirst) {
		t.Fatalf("row0 = %v", rows.Rows[0].Bytes)
	}
	wantLast := []int{'0', '.', '0', '\n'}
	if !equalInts(rows.Rows[1].Bytes, wantLast) {
		t.Fatalf("row1 = %v", rows.Rows[1].Bytes)
	}

	// Unknown sample kind is a clean 400.
	rec = doJSON(t, h, "POST", "/api/sessions/sample", map[string]any{"kind": "nope"})
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("unknown sample status = %d", rec.Code)
	}
}

func TestOversizeUploadRejected(t *testing.T) {
	app := newTestApp(t)
	h := app.Handler()
	big := make([]byte, hexedit.MaxFileSize+1)
	rec := doRaw(t, h, "POST", "/api/sessions?name=big.bin", big, "application/octet-stream")
	if rec.Code != http.StatusRequestEntityTooLarge {
		t.Fatalf("oversize status = %d body=%s", rec.Code, rec.Body.String())
	}
}

func TestUnknownSessionAndBadJSON(t *testing.T) {
	app := newTestApp(t)
	h := app.Handler()
	rec := doJSON(t, h, "GET", "/api/sessions/deadbeefdeadbeef/rows", nil)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("unknown session = %d", rec.Code)
	}
	rec = doJSON(t, h, "POST", "/api/sessions/deadbeefdeadbeef/byte", map[string]any{})
	if rec.Code != http.StatusNotFound {
		t.Fatalf("byte on missing session = %d", rec.Code)
	}
	// Bad JSON to a live session.
	rec = doRaw(t, h, "POST", "/api/sessions/sample", []byte(`{not json`), "application/json")
	// sample endpoint ignores parse errors on non-empty? It returns 400 for bad JSON.
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("bad sample json = %d %s", rec.Code, rec.Body.String())
	}
}

func equalInts(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
