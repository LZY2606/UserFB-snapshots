package app

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

func taskViewOf(t *testing.T, srv *Server, id string) TaskView {
	t.Helper()
	v, err := srv.Manager.GetTask(id)
	if err != nil {
		t.Fatal(err)
	}
	return v
}

func TestHTTPFlowAndPages(t *testing.T) {
	srv, _ := newTestServer(t)
	// No listening socket: the sandbox may forbid port binding, so requests go
	// straight through the real handler with an in-memory recorder.
	h := srv.Handler()
	get := func(path string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, path, nil))
		return rec
	}
	post := func(path, body string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, httptest.NewRequest(http.MethodPost, path, strings.NewReader(body)))
		return rec
	}
	page := get("/")
	if page.Code != 200 || !strings.Contains(page.Body.String(), "离线发布包") {
		t.Fatalf("index page = %d", page.Code)
	}
	js := get("/app.js")
	if js.Code != 200 || js.Header().Get("Content-Type") == "" {
		t.Fatalf("app.js = %d %s", js.Code, js.Header().Get("Content-Type"))
	}

	// Create a document and a task through the public API.
	resp := post("/api/documents", `{"name":"页面文档"}`)
	var doc Document
	decodeInto(t, resp, &doc)
	if doc.ID == "" {
		t.Fatal("no document id")
	}
	resp = post("/api/tasks", `{"documentId":"`+doc.ID+`","name":"页面任务"}`)
	var view TaskView
	decodeInto(t, resp, &view)
	if view.ID == "" || view.DownloadURL == "" {
		t.Fatal("task creation response incomplete")
	}
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if taskViewOf(t, srv, view.ID).State == StateCompleted {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	v := taskViewOf(t, srv, view.ID)
	if v.State != StateCompleted || !v.DownloadAvailable {
		t.Fatalf("task did not complete over HTTP: %+v", v)
	}
	dl := get(v.DownloadURL)
	if dl.Code != 200 || dl.Header().Get("Content-Type") != "application/zip" {
		t.Fatalf("download = %d %q", dl.Code, dl.Header().Get("Content-Type"))
	}
	if cd := dl.Header().Get("Content-Disposition"); !strings.Contains(cd, "filename*=UTF-8''") {
		t.Fatalf("content disposition = %q", cd)
	}

	// Refresh semantics: GET /api/tasks returns the task again, same id and URL.
	resp = get("/api/tasks")
	var list struct {
		Tasks []TaskView `json:"tasks"`
	}
	decodeInto(t, resp, &list)
	found := false
	for _, x := range list.Tasks {
		if x.ID == view.ID && x.DownloadURL == view.DownloadURL {
			found = true
		}
	}
	if !found {
		t.Fatal("task not listed for refresh/reconnect")
	}

	// Path traversal rejected.
	bad := get("/downloads/..%2Ftasks%2F" + view.ID + ".zip")
	if bad.Code != 404 {
		t.Fatalf("traversal download = %d", bad.Code)
	}
}

func TestHTTPCancelAndResume(t *testing.T) {
	srv, _ := newTestServer(t)
	h := srv.Handler()
	doc, err := srv.Store.CreateDocument("Cancel")
	if err != nil {
		t.Fatal(err)
	}
	post := func(path, body string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, httptest.NewRequest(http.MethodPost, path, strings.NewReader(body)))
		return rec
	}
	get := func(path string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, path, nil))
		return rec
	}
	resp := post("/api/tasks", `{"documentId":"`+doc.ID+`","name":"c","pauseAt":["before-rename"]}`)
	var v TaskView
	decodeInto(t, resp, &v)
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if taskViewOf(t, srv, v.ID).State == StatePaused {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	resp = post("/api/tasks/"+v.ID+"/cancel", `{}`)
	var canceled TaskView
	decodeInto(t, resp, &canceled)
	if canceled.State != StateCanceled || canceled.Committed {
		t.Fatalf("cancel = %s", canceled.State)
	}
	dl := get(v.DownloadURL)
	if dl.Code != 404 {
		t.Fatalf("canceled download = %d", dl.Code)
	}

	// Resume a paused task over HTTP.
	resp = post("/api/tasks", `{"documentId":"`+doc.ID+`","name":"r","pauseAt":["after-collect"]}`)
	var r TaskView
	decodeInto(t, resp, &r)
	deadline = time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if taskViewOf(t, srv, r.ID).State == StatePaused {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	resp = post("/api/tasks/"+r.ID+"/resume", `{}`)
	var resumed TaskView
	decodeInto(t, resp, &resumed)
	if resumed.State == StatePaused {
		t.Fatal("resume left task paused")
	}
	deadline = time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if taskViewOf(t, srv, r.ID).State == StateCompleted {
			break
		}
		time.Sleep(5 * time.Millisecond)
	}
	if got := taskViewOf(t, srv, r.ID); got.State != StateCompleted || !got.DownloadAvailable {
		t.Fatalf("resumed task = %s", got.State)
	}
}

func decodeInto(t *testing.T, rec *httptest.ResponseRecorder, v any) {
	t.Helper()
	if rec.Code < 200 || rec.Code >= 300 {
		t.Fatalf("status %d: %s", rec.Code, rec.Body.String())
	}
	if err := json.NewDecoder(rec.Body).Decode(v); err != nil {
		t.Fatal(err)
	}
}
