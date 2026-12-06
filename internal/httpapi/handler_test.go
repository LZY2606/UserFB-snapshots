package httpapi_test

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
	"testing/fstest"

	"component-tree/internal/httpapi"
	"component-tree/internal/service"
)

func call(t *testing.T, h http.Handler, body map[string]any) map[string]any {
	t.Helper()
	buf, _ := json.Marshal(body)
	req := httptest.NewRequest(http.MethodPost, "/api", bytes.NewReader(buf))
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("op %v -> status %d body %s", body["op"], rec.Code, rec.Body.String())
	}
	var out map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &out); err != nil {
		t.Fatalf("decode: %v body=%s", err, rec.Body.String())
	}
	if out["ok"] != true {
		t.Fatalf("op %v not ok: %v", body["op"], out)
	}
	return out["result"].(map[string]any)
}

// 通过真实 HTTP Handler 验证四态与暂停/过期回复链路。
func TestHTTPHandlerFourStatesAndStaleReply(t *testing.T) {
	svc := service.New()
	if _, err := svc.Handle(service.Request{Op: "seed-demo"}); err != nil {
		t.Fatal(err)
	}
	assets := fstest.MapFS{"index.html": &fstest.MapFile{Data: []byte("<html></html>")}}
	h := httpapi.New(svc, assets).Mux()

	// 静态资源由同一个 mux 提供（FileServer 会把 /index.html 规范重定向到 /）。
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("static asset status = %d", rec.Code)
	}

	call(t, h, map[string]any{"op": "intent", "nodeId": "home", "intent": "include"})
	view := call(t, h, map[string]any{"op": "view", "nodeId": "home"})
	if view["state"] != "unknown" {
		t.Fatalf("home before load = %v, want unknown", view["state"])
	}

	call(t, h, map[string]any{"op": "pause"})
	pending := call(t, h, map[string]any{"op": "load", "parentId": "home"})
	if pending["pending"] != true {
		t.Fatalf("paused load should be pending: %v", pending)
	}
	call(t, h, map[string]any{"op": "move", "nodeId": "nav", "newParentId": "shared"})
	resumed := call(t, h, map[string]any{"op": "resume"})
	replies := resumed["replies"].([]any)
	r0 := replies[0].(map[string]any)
	if r0["stale"] != true {
		t.Fatalf("resumed reply should be stale after move: %v", r0)
	}

	tree := call(t, h, map[string]any{"op": "tree", "parentId": "home"})
	if tree["loaded"] != false || len(tree["children"].([]any)) != 0 {
		t.Fatalf("stale reply must not attach members: %v", tree)
	}
	fresh := call(t, h, map[string]any{"op": "load", "parentId": "home"})
	reply := fresh["reply"].(map[string]any)
	if reply["stale"] != false {
		t.Fatalf("re-request should be fresh: %v", reply)
	}
	for _, c := range reply["children"].([]any) {
		if c.(map[string]any)["id"] == "nav" {
			t.Fatal("moved node nav must not be re-attached to old parent")
		}
	}
}
