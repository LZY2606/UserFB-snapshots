package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func post(t *testing.T, h http.Handler, path, body string) (int, map[string]any) {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, req)
	var out map[string]any
	_ = json.Unmarshal(rr.Body.Bytes(), &out)
	return rr.Code, out
}

func get(t *testing.T, h http.Handler, path string) (int, map[string]any) {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, path, nil)
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, req)
	var out map[string]any
	_ = json.Unmarshal(rr.Body.Bytes(), &out)
	return rr.Code, out
}

func TestHTTPDrillFlow(t *testing.T) {
	h := newHandler()
	code, body := post(t, h, "/api/sessions", `{}`)
	if code != 200 || body["ok"] != true {
		t.Fatalf("create session: %d %v", code, body)
	}
	id, _ := body["id"].(string)
	if id == "" {
		t.Fatal("missing session id")
	}

	act := func(action string) map[string]any {
		code, b := post(t, h, "/api/sessions/"+id+"/action", action)
		if code != 200 || b["ok"] != true {
			t.Fatalf("action %s: %d %v", action, code, b)
		}
		return b
	}
	act(`{"action":"start"}`)
	act(`{"action":"advance","to":30}`)

	_, st := get(t, h, "/api/sessions/"+id)
	state := st["state"].(map[string]any)
	if state["clock"].(float64) != 30 || state["pageStatus"] != "loading" {
		t.Fatalf("after partial download: %v", state)
	}
	cur := state["currentRequest"].(string)
	reqs := state["requests"].([]any)
	r := reqs[0].(map[string]any)
	if r["received"] != "hello wor" || r["confirmedBytes"].(float64) != 9 {
		t.Fatalf("received bytes wrong: %v", r)
	}

	// The page UI must show the actual received content; verify the HTML shell
	// carries the raw-payload element rather than a fake progress bar.
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, httptest.NewRequest(http.MethodGet, "/", nil))
	html := rr.Body.String()
	for _, want := range []string{`id="received-payload"`, `id="confirmed-bytes"`, `id="queue-table"`} {
		if !strings.Contains(html, want) {
			t.Fatalf("index.html missing %s", want)
		}
	}

	act(`{"action":"cancel","request":"` + cur + `"}`)
	act(`{"action":"retry"}`)
	act(`{"action":"advance","to":80}`)
	_, st = get(t, h, "/api/sessions/"+id)
	state = st["state"].(map[string]any)
	if state["pageStatus"] != "completed" {
		t.Fatalf("retry did not complete: %v", state["pageStatus"])
	}
	_, replayBody := post(t, h, "/api/sessions/"+id+"/action", `{"action":"replay"}`)
	rep := replayBody["replay"].(map[string]any)
	if rep["identical"] != true {
		t.Fatalf("replay diverged: %v", rep)
	}
}

func TestStaticAssetsAndScript(t *testing.T) {
	h := newHandler()
	for _, p := range []string{"/", "/app.js", "/app.css"} {
		rr := httptest.NewRecorder()
		h.ServeHTTP(rr, httptest.NewRequest(http.MethodGet, p, nil))
		if rr.Code != 200 {
			t.Fatalf("%s -> %d", p, rr.Code)
		}
	}
	code, body := get(t, h, "/api/script")
	if code != 200 || body["ok"] != true {
		t.Fatalf("script endpoint: %d %v", code, body)
	}
	script := body["script"].(map[string]any)
	if script["start"].(map[string]any)["requestId"] != "r1" {
		t.Fatalf("default start plan = %v", script["start"])
	}
}

func TestCustomScriptPerSession(t *testing.T) {
	h := newHandler()
	custom := `{"script":{"start":{"requestId":"x1","events":[{"time":5,"action":"chunk","data":"XY"},{"time":10,"action":"complete"}]}}}`
	code, body := post(t, h, "/api/sessions", custom)
	if code != 200 {
		t.Fatalf("custom script rejected: %d %v", code, body)
	}
	id := body["id"].(string)
	if _, b := post(t, h, "/api/sessions/"+id+"/action", `{"action":"start"}`); b["ok"] != true {
		t.Fatalf("start failed: %v", b)
	}
	_, b := post(t, h, "/api/sessions/"+id+"/action", `{"action":"advance","to":10}`)
	state := b["state"].(map[string]any)
	req := state["requests"].([]any)[0].(map[string]any)
	if req["received"] != "XY" || state["pageStatus"] != "completed" {
		t.Fatalf("custom plan state: %v", state)
	}
}

func TestBadScriptRejected(t *testing.T) {
	h := newHandler()
	bad := `{"script":{"start":{"requestId":"x1","events":[{"time":-3,"action":"chunk","data":"q"}]}}}`
	code, body := post(t, h, "/api/sessions", bad)
	if code != 400 || body["ok"] != false {
		t.Fatalf("bad script accepted: %d %v", code, body)
	}
}
