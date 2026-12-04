package webapi

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"testing"

	"protocast/internal/engine"
	"protocast/internal/store"
)

// These tests drive the full HTTP stack through httptest, which needs no
// TCP port binding, so they run even in sandboxes where listen is forbidden.
func newTestServer(t *testing.T) (*Server, *engine.Engine) {
	t.Helper()
	st, err := store.Open(filepath.Join(t.TempDir(), "data"))
	if err != nil {
		t.Fatalf("store: %v", err)
	}
	eng := engine.New(st)
	return New(eng), eng
}

func call(t *testing.T, h http.Handler, method, path string, body any) map[string]any {
	t.Helper()
	var rdr *bytes.Reader
	if body != nil {
		raw, _ := json.Marshal(body)
		rdr = bytes.NewReader(raw)
	} else {
		rdr = bytes.NewReader(nil)
	}
	req := httptest.NewRequest(method, path, rdr)
	req.Header.Set("Content-Type", "application/json")
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code >= 400 {
		t.Fatalf("%s %s -> %d: %s", method, path, rec.Code, rec.Body.String())
	}
	var env struct {
		OK   bool            `json:"ok"`
		Data json.RawMessage `json:"data"`
		Err  string          `json:"error"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &env); err != nil {
		t.Fatalf("decode: %v body=%s", err, rec.Body.String())
	}
	if !env.OK {
		t.Fatalf("api error: %s", env.Err)
	}
	var data map[string]any
	_ = json.Unmarshal(env.Data, &data)
	return data
}

func TestHTTPEndToEnd(t *testing.T) {
	srv, _ := newTestServer(t)
	h := srv.Handler()

	// seed the sample design
	seeded := call(t, h, "POST", "/api/seed", nil)
	protoID, _ := seeded["id"].(string)
	if protoID == "" {
		t.Fatal("seed 未返回原型")
	}

	// start a playback
	sessData := call(t, h, "POST", "/api/sessions", map[string]string{"prototype_id": protoID})
	sessID, _ := sessData["id"].(string)

	// press start -> poweron (guard power==true is false before the jump)
	press := call(t, h, "POST", "/api/sessions/"+sessID+"/press", map[string]string{"button_id": "start"})
	view := press["view"].(map[string]any)
	page := view["page"].(map[string]any)
	if page["id"] != "poweron" {
		t.Fatalf("期望落到 poweron，实际 %v", page["id"])
	}

	// power on: one unconfirmed request with a unique ID
	press = call(t, h, "POST", "/api/sessions/"+sessID+"/press", map[string]string{"button_id": "power_on"})
	step := press["step"].(map[string]any)
	reqs := step["requests"].([]any)
	if len(reqs) != 1 {
		t.Fatalf("期望 1 条请求，实际 %d", len(reqs))
	}
	firstReq := reqs[0].(map[string]any)
	if firstReq["confirmed"].(bool) {
		t.Fatal("新请求不能伪装成已完成")
	}

	// collector lists it under pending, separate from confirmed
	coll := call(t, h, "GET", "/api/requests", nil)
	pending := coll["pending"].([]any)
	all := coll["all"].([]any)
	if len(pending) != 1 || len(all) != 1 {
		t.Fatalf("收集器计数错误 pending=%d all=%d", len(pending), len(all))
	}

	// confirm it
	call(t, h, "POST", "/api/requests/"+firstReq["id"].(string)+"/confirm", nil)
	coll = call(t, h, "GET", "/api/requests", nil)
	if len(coll["pending"].([]any)) != 0 {
		t.Fatal("确认后 pending 应为空，未确认请求不能伪装成已完成")
	}
	rec := coll["all"].([]any)[0].(map[string]any)
	if !rec["confirmed"].(bool) {
		t.Fatal("确认状态未持久化")
	}

	// rewind to root then reopen: no duplicate request is ever emitted
	viewData := call(t, h, "GET", "/api/sessions/"+sessID, nil)
	session := viewData["session"].(map[string]any)
	rootID := session["root_id"].(string)
	call(t, h, "POST", "/api/sessions/"+sessID+"/rewind", map[string]string{"node_id": rootID})
	call(t, h, "GET", "/api/sessions/"+sessID, nil) // reopen same playback
	coll = call(t, h, "GET", "/api/requests", nil)
	if len(coll["all"].([]any)) != 1 {
		t.Fatal("回退/重放/重开不得重复发请求")
	}

	// branch from the root: new node is a sibling under the root and the old
	// path remains stored but off the active branch.
	press = call(t, h, "POST", "/api/sessions/"+sessID+"/press", map[string]string{"button_id": "start"})
	view = press["view"].(map[string]any)
	tree := view["tree"].([]any)
	active, inactive := 0, 0
	for _, n := range tree {
		node := n.(map[string]any)
		if node["on_active"].(bool) {
			active++
		} else {
			inactive++
		}
	}
	if active != 2 || inactive != 2 {
		t.Fatalf("分支后活动节点应 2 个、旧分支节点 2 个，实际 active=%d inactive=%d", active, inactive)
	}
}

func TestHTTPValidationError(t *testing.T) {
	srv, _ := newTestServer(t)
	req := httptest.NewRequest("POST", "/api/prototypes",
		bytes.NewReader([]byte(`{"id":"bad","name":"bad","start_page":"missing","variables":[],"pages":[]}`)))
	rec := httptest.NewRecorder()
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("非法原型应返回 400，实际 %d", rec.Code)
	}
	var env map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &env)
	if env["ok"].(bool) {
		t.Fatal("错误响应 ok 必须为 false")
	}
}

func TestStaticIndexServed(t *testing.T) {
	srv, _ := newTestServer(t)
	req := httptest.NewRequest("GET", "/", nil)
	rec := httptest.NewRecorder()
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("首页应 200，实际 %d", rec.Code)
	}
	if !bytes.Contains(rec.Body.Bytes(), []byte("ProtoCast")) {
		t.Fatal("嵌入的前端首页未正确提供")
	}
}
