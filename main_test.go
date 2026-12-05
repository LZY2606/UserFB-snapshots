package main

import (
	"bytes"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func loadMappingForTest(t *testing.T, name string) Mapping {
	t.Helper()
	b, err := dataFS.ReadFile(name)
	if err != nil {
		t.Fatalf("read %s: %v", name, err)
	}
	var m Mapping
	if err := json.Unmarshal(b, &m); err != nil {
		t.Fatalf("parse %s: %v", name, err)
	}
	return m
}

func TestEmbeddedDocumentsAndMappingsAreValid(t *testing.T) {
	srv, err := newServer()
	if err != nil {
		t.Fatalf("newServer: %v", err)
	}
	if len(srv.docs) != 2 {
		t.Fatalf("expect 2 documents, got %d", len(srv.docs))
	}
	for _, id := range []string{"original", "rewrite"} {
		d := srv.docs[id]
		if len(d.Blocks) < 20 {
			t.Fatalf("document %s has too few blocks: %d", id, len(d.Blocks))
		}
		if errs := validateDocuments(d); len(errs) > 0 {
			t.Fatalf("document %s invalid: %v", id, errs)
		}
	}
	for _, name := range []string{"data/mapping.json", "data/mapping-alt.json"} {
		m := loadMappingForTest(t, name)
		if errs := validateMapping(srv.docs, m); len(errs) > 0 {
			t.Fatalf("%s invalid: %v", name, errs)
		}
	}

	// 初版必须包含任务要求的演示形状：G2 为 1 个原文块 → 3 个改写块（一对多），
	// G3 为 2 → 1（多对一），G12 右侧为空（空侧 = 无对照）。
	v1 := loadMappingForTest(t, "data/mapping.json")
	byID := map[string]Group{}
	for _, g := range v1.Groups {
		byID[g.ID] = g
	}
	if g := byID["G2"]; len(g.Left) != 1 || len(g.Right) != 3 {
		t.Fatalf("G2 should be 1->3, got %d->%d", len(g.Left), len(g.Right))
	}
	if g := byID["G3"]; len(g.Left) != 2 || len(g.Right) != 1 {
		t.Fatalf("G3 should be 2->1, got %d->%d", len(g.Left), len(g.Right))
	}
	if g := byID["G12"]; len(g.Right) != 0 || len(g.Left) != 2 {
		t.Fatalf("G12 should be 2 left -> 0 right, got %d->%d", len(g.Left), len(g.Right))
	}
}

func TestValidateMappingRejectsCrossingAndSharedBlocks(t *testing.T) {
	srv, err := newServer()
	if err != nil {
		t.Fatalf("newServer: %v", err)
	}
	base := loadMappingForTest(t, "data/mapping.json")

	// 交叉顺序：把 G9（o-4-4，靠后）放到 G1（o-1-2，靠前）之前。
	cross := base
	cross.Groups = append([]Group{base.Groups[8]}, append([]Group{}, base.Groups...)...)
	// 上面复制会让 G9 同时出现在两个位置；先构造干净的交叉表：
	cross = base
	cross.Groups = []Group{base.Groups[8], base.Groups[0]}
	if errs := validateMapping(srv.docs, cross); len(errs) == 0 {
		t.Fatal("expected crossing groups to be rejected")
	}

	// 共享块：G1 与一个新组同时引用 o-1-2。
	shared := base
	shared.Groups = append(append([]Group{}, base.Groups...), Group{
		ID: "GX", Left: []string{"o-1-2"}, Right: []string{"r-end-1"},
	})
	if errs := validateMapping(srv.docs, shared); len(errs) == 0 {
		t.Fatal("expected shared block to be rejected")
	}

	// 双空组必须拒绝。
	bothEmpty := base
	bothEmpty.Groups = append(append([]Group{}, base.Groups...), Group{ID: "GY"})
	if errs := validateMapping(srv.docs, bothEmpty); len(errs) == 0 {
		t.Fatal("expected both-empty group to be rejected")
	}

	// 引用不存在的块必须拒绝。
	unknown := base
	unknown.Groups[0].Left = []string{"o-does-not-exist"}
	if errs := validateMapping(srv.docs, unknown); len(errs) == 0 {
		t.Fatal("expected unknown block reference to be rejected")
	}
}

func TestHTTPEndpoints(t *testing.T) {
	srv, err := newServer()
	if err != nil {
		t.Fatalf("newServer: %v", err)
	}
	h := srv.routes()

	// 首页与静态前端资源。
	type assetExpect struct {
		path string
		mime string
	}
	for _, a := range []assetExpect{
		{"/", "text/html"},
		{"/app.js", "text/javascript"},
		{"/engine.mjs", "text/javascript"},
		{"/arbitrator.mjs", "text/javascript"},
		{"/replay.mjs", "text/javascript"},
		{"/styles.css", "text/css"},
	} {
		req := httptest.NewRequest(http.MethodGet, a.path, nil)
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		if rec.Code != http.StatusOK {
			t.Fatalf("GET %s -> %d (want 200)", a.path, rec.Code)
		}
		if ct := rec.Header().Get("Content-Type"); !strings.Contains(ct, a.mime) {
			t.Fatalf("GET %s Content-Type=%q want containing %q", a.path, ct, a.mime)
		}
	}

	// 文档 API。
	req := httptest.NewRequest(http.MethodGet, "/api/documents/original", nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("GET document -> %d", rec.Code)
	}
	var doc Document
	if err := json.Unmarshal(rec.Body.Bytes(), &doc); err != nil {
		t.Fatalf("bad document JSON: %v", err)
	}
	if doc.ID != "original" || len(doc.Blocks) < 20 {
		t.Fatalf("unexpected document: %s blocks=%d", doc.ID, len(doc.Blocks))
	}

	// 对应表版本。
	req = httptest.NewRequest(http.MethodGet, "/api/mapping?version=alt", nil)
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "manual-v2") {
		t.Fatalf("GET mapping alt -> code=%d body=%s", rec.Code, rec.Body.String()[:min(200, len(rec.Body.Bytes()))])
	}

	// 校验接口：合法表。
	valid := loadMappingForTest(t, "data/mapping.json")
	body, _ := json.Marshal(map[string]any{"mapping": valid})
	req = httptest.NewRequest(http.MethodPost, "/api/mapping/validate", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("validate valid -> %d %s", rec.Code, rec.Body.String())
	}

	// 校验接口：非法表（交叉）。
	bad := Mapping{Version: "bad", Groups: []Group{
		{ID: "A", Left: []string{"o-4-4"}, Right: []string{"r-4-4"}},
		{ID: "B", Left: []string{"o-1-2"}, Right: []string{"r-1-1"}},
	}}
	body, _ = json.Marshal(bad)
	req = httptest.NewRequest(http.MethodPost, "/api/mapping/validate", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	var vr struct {
		OK     bool     `json:"ok"`
		Errors []string `json:"errors"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &vr); err != nil {
		t.Fatalf("validate response JSON: %v", err)
	}
	if vr.OK || len(vr.Errors) == 0 {
		t.Fatalf("expected validation errors for crossing table, got %+v", vr)
	}

	// POST /api/mapping 接受合法自定义表并成为当前表；reset 回到 v1。
	custom := valid
	custom.Version = "custom-test"
	body, _ = json.Marshal(custom)
	req = httptest.NewRequest(http.MethodPost, "/api/mapping", bytes.NewReader(body))
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("POST mapping -> %d %s", rec.Code, rec.Body.String())
	}
	req = httptest.NewRequest(http.MethodGet, "/api/mapping", nil)
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if !strings.Contains(rec.Body.String(), "custom-test") {
		t.Fatalf("custom mapping not served: %s", rec.Body.String()[:300])
	}
	req = httptest.NewRequest(http.MethodPost, "/api/mapping/reset", nil)
	rec = httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "manual-v1") {
		t.Fatalf("reset -> %d %s", rec.Code, rec.Body.String()[:200])
	}
}

func min(a, b int) int {
	if a < b {
		return a
	}
	return b
}
