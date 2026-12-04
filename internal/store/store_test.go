package store

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestPublishIncrementsVersion(t *testing.T) {
	s := New()
	cur, ok := s.Get("pen-a")
	if !ok || cur.Version != 1 {
		t.Fatalf("seed: %+v ok=%v", cur, ok)
	}
	next, errs := s.Publish("pen-a", Draft{
		Curve: [][2]float64{{0, 0}, {0.5, 0.6}, {1, 1}},
		Press: 0.25, Release: 0.12,
	})
	if len(errs) != 0 || next.Version != 2 {
		t.Fatalf("publish: %+v errs=%v", next, errs)
	}
}

func TestPublishRejectsInvalid(t *testing.T) {
	s := New()
	cases := []Draft{
		{Curve: [][2]float64{{0, 0}, {0.5, 0.6}, {0.4, 0.7}, {1, 1}}, Press: 0.3, Release: 0.1}, // 输入不递增
		{Curve: [][2]float64{{0, 0}, {0.6, 0.7}, {0.8, 0.4}, {1, 1}}, Press: 0.3, Release: 0.1}, // 输出下降
		{Curve: [][2]float64{{0, 0}, {0.5, 0.5}, {1, 0.9}}, Press: 0.3, Release: 0.1},           // 末点未固定
		{Curve: [][2]float64{{0, 0}, {1, 1}}, Press: 0.1, Release: 0.2},                         // press<=release
	}
	for i, d := range cases {
		if _, errs := s.Publish("pen-a", d); len(errs) == 0 {
			t.Fatalf("case %d should be rejected", i)
		}
	}
	cur, _ := s.Get("pen-a")
	if cur.Version != 1 {
		t.Fatalf("rejected drafts must not change published config, got version %d", cur.Version)
	}
}

// 通过 httptest 直接调用 HTTP 处理器，验证与 cmd/server 相同的路由行为。
func TestHTTPRoutes(t *testing.T) {
	s := New()
	mux := http.NewServeMux()
	s.RegisterRoutes(mux)

	do := func(method, target, body string) (int, map[string]any) {
		r := httptest.NewRequest(method, target, strings.NewReader(body))
		w := httptest.NewRecorder()
		mux.ServeHTTP(w, r)
		var v map[string]any
		_ = json.Unmarshal(w.Body.Bytes(), &v)
		return w.Code, v
	}

	code, cfg := do("GET", "/api/devices/pen-a/config", "")
	if code != 200 || cfg["version"].(float64) != 1 {
		t.Fatalf("get: code=%d cfg=%v", code, cfg)
	}
	code, cfg = do("POST", "/api/devices/pen-a/config",
		`{"curve":[[0,0],[0.5,0.6],[1,1]],"press":0.25,"release":0.12}`)
	if code != 200 || cfg["version"].(float64) != 2 {
		t.Fatalf("publish: code=%d cfg=%v", code, cfg)
	}
	code, body := do("POST", "/api/devices/pen-a/config",
		`{"curve":[[0,0],[0.5,0.6],[0.4,0.7],[1,1]],"press":0.3,"release":0.1}`)
	if code != 400 || len(body["errors"].([]any)) == 0 {
		t.Fatalf("invalid curve: code=%d body=%v", code, body)
	}
	code, _ = do("POST", "/api/devices/pen-a/config",
		`{"curve":[[0,0],[1,1]],"press":0.1,"release":0.2}`)
	if code != 400 {
		t.Fatalf("press<=release must be 400, got %d", code)
	}
	code, _ = do("GET", "/api/devices/pen-z/config", "")
	if code != 404 {
		t.Fatalf("unknown device must be 404, got %d", code)
	}
	code, cfg = do("GET", "/api/devices/pen-a/config", "")
	if cfg["version"].(float64) != 2 {
		t.Fatalf("rejected saves must not bump version, got %v", cfg["version"])
	}
}
