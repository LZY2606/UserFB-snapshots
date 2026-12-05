package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func doRequest(t *testing.T, h http.Handler, method, target string, body []byte) *httptest.ResponseRecorder {
	t.Helper()
	var reader *bytes.Reader
	if body != nil {
		reader = bytes.NewReader(body)
	} else {
		reader = bytes.NewReader(nil)
	}
	req := httptest.NewRequest(method, target, reader)
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestHealthAndEmbeddedPage(t *testing.T) {
	h := NewServer(NewStore(t.TempDir()))

	rec := doRequest(t, h, http.MethodGet, "/api/health", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("health status = %d, body=%s", rec.Code, rec.Body.String())
	}
	var health map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &health); err != nil || health["ok"] != true {
		t.Fatalf("health body unexpected: %s err=%v", rec.Body.String(), err)
	}

	rec = doRequest(t, h, http.MethodGet, "/", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("index status = %d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "DOM 事件传播调试器") {
		t.Fatal("index.html 缺少应用标题")
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "text/html") {
		t.Fatalf("index Content-Type = %q", ct)
	}

	rec = doRequest(t, h, http.MethodGet, "/app.js", nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("app.js status = %d", rec.Code)
	}
	if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, "javascript") {
		t.Fatalf("app.js Content-Type = %q（模块脚本要求 JavaScript MIME）", ct)
	}
	if !strings.Contains(rec.Body.String(), "createRun") {
		t.Fatal("app.js 未调用引擎 createRun")
	}

	rec = doRequest(t, h, http.MethodGet, "/engine.js", nil)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "projectView") {
		t.Fatalf("engine.js 未正确内嵌: code=%d", rec.Code)
	}

	rec = doRequest(t, h, http.MethodGet, "/api/does-not-exist", nil)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("未知 API 应 404，got %d", rec.Code)
	}
}

func TestSessionTraceLifecycle(t *testing.T) {
	store := NewStore(t.TempDir())
	h := NewServer(store)

	rec := doRequest(t, h, http.MethodPost, "/api/sessions", []byte(`{"name":"教学会话"}`))
	if rec.Code != http.StatusCreated {
		t.Fatalf("create session status=%d body=%s", rec.Code, rec.Body.String())
	}
	var sess Session
	if err := json.Unmarshal(rec.Body.Bytes(), &sess); err != nil {
		t.Fatalf("decode session: %v", err)
	}
	if sess.ID == "" || sess.Name != "教学会话" || len(sess.Traces) != 0 {
		t.Fatalf("session 内容异常: %+v", sess)
	}

	rec = doRequest(t, h, http.MethodGet, "/api/sessions", nil)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), sess.ID) {
		t.Fatalf("session list 异常: code=%d body=%s", rec.Code, rec.Body.String())
	}

	workspace := []byte(`{"nodes":[{"id":"doc"}],"listeners":{}}`)
	rec = doRequest(t, h, http.MethodPut, "/api/sessions/"+sess.ID+"/workspace", workspace)
	if rec.Code != http.StatusOK {
		t.Fatalf("save workspace status=%d body=%s", rec.Code, rec.Body.String())
	}

	traceBody := []byte(`{"id":"tr_demo_1","name":"封闭根恢复","spec":{"composed":true},"run":{"steps":[{"seq":0}]}}`)
	rec = doRequest(t, h, http.MethodPost, "/api/sessions/"+sess.ID+"/traces", traceBody)
	if rec.Code != http.StatusCreated {
		t.Fatalf("add trace status=%d body=%s", rec.Code, rec.Body.String())
	}
	var addResp map[string]any
	_ = json.Unmarshal(rec.Body.Bytes(), &addResp)
	if addResp["traceId"] != "tr_demo_1" {
		t.Fatalf("traceId 回显异常: %v", addResp)
	}

	rec = doRequest(t, h, http.MethodGet, "/api/sessions/"+sess.ID, nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("get session status=%d", rec.Code)
	}
	var fetched Session
	if err := json.Unmarshal(rec.Body.Bytes(), &fetched); err != nil {
		t.Fatal(err)
	}
	if len(fetched.Traces) != 1 || fetched.Traces[0].ID != "tr_demo_1" {
		t.Fatalf("轨迹未持久化到会话: %+v", fetched.Traces)
	}
	if !bytes.Contains(fetched.Workspace, []byte(`"id":"doc"`)) {
		t.Fatal("工作区未保存")
	}

	rec = doRequest(t, h, http.MethodGet, "/api/sessions/"+sess.ID+"/traces/tr_demo_1", nil)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), `"seq":0`) {
		t.Fatalf("获取轨迹原文异常: code=%d body=%s", rec.Code, rec.Body.String())
	}

	// 同 ID 轨迹重复提交应 upsert 而不是追加。
	rec = doRequest(t, h, http.MethodPost, "/api/sessions/"+sess.ID+"/traces",
		[]byte(`{"id":"tr_demo_1","name":"封闭根恢复-更新","run":{"steps":[]}}`))
	if rec.Code != http.StatusCreated {
		t.Fatalf("upsert trace status=%d", rec.Code)
	}
	rec = doRequest(t, h, http.MethodGet, "/api/sessions/"+sess.ID, nil)
	_ = json.Unmarshal(rec.Body.Bytes(), &fetched)
	if len(fetched.Traces) != 1 || fetched.Traces[0].Name != "封闭根恢复-更新" {
		t.Fatalf("轨迹 upsert 异常: %+v", fetched.Traces)
	}

	rec = doRequest(t, h, http.MethodDelete, "/api/sessions/"+sess.ID, nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("delete session status=%d", rec.Code)
	}
	rec = doRequest(t, h, http.MethodGet, "/api/sessions/"+sess.ID, nil)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("删除后应 404，got %d", rec.Code)
	}

	// 非法 JSON 与不存在会话。
	rec = doRequest(t, h, http.MethodPost, "/api/sessions", []byte(`{not json`))
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("非法 JSON 应 400，got %d", rec.Code)
	}
	rec = doRequest(t, h, http.MethodPost, "/api/sessions/nope/traces", traceBody)
	if rec.Code != http.StatusNotFound {
		t.Fatalf("向不存在会话写轨迹应 404，got %d", rec.Code)
	}
}

func TestStorePersistenceAcrossInstances(t *testing.T) {
	dir := t.TempDir()
	store1 := NewStore(dir)
	h1 := NewServer(store1)
	rec := doRequest(t, h1, http.MethodPost, "/api/sessions", []byte(`{"name":"持久化会话"}`))
	var sess Session
	_ = json.Unmarshal(rec.Body.Bytes(), &sess)

	store2 := NewStore(dir)
	h2 := NewServer(store2)
	rec = doRequest(t, h2, http.MethodGet, "/api/sessions/"+sess.ID, nil)
	if rec.Code != http.StatusOK {
		t.Fatalf("重新打开存储后会话应存在，status=%d", rec.Code)
	}
	if !strings.Contains(rec.Body.String(), "持久化会话") {
		t.Fatalf("会话内容未从 store.json 恢复: %s", rec.Body.String())
	}
}
