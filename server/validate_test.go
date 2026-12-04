package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func baseLayers() []Layer {
	return []Layer{{ID: "default", Label: "默认层"}, {ID: "shift", Label: "Shift 层"}}
}

// demoLayout 是 materials/cases.json 三个场景所依赖结构的 Go 镜像：
// root -> acute（fallback ´）-> double，且 acute 的 KeyX 无边（未匹配回退）。
func demoLayout() *Layout {
	return &Layout{
		Format: "deadkey-layout/1",
		Name:   "材料示例",
		Layers: baseLayers(),
		States: []State{
			{ID: "root", Name: "根", Root: true},
			{ID: "acute", Name: "急性重音", Fallback: "´"},
			{ID: "diaeresis", Name: "分音", Fallback: "¨"},
			{ID: "double", Name: "双前缀", Fallback: "´¨"},
		},
		Edges: []Edge{
			{ID: "e1", From: "root", Layer: "default", Code: "Quote", Kind: "prefix", To: "acute"},
			{ID: "e2", From: "root", Layer: "shift", Code: "Quote", Kind: "prefix", To: "diaeresis"},
			{ID: "e3", From: "acute", Layer: "default", Code: "KeyA", Kind: "commit", To: "root", Output: "á"},
			{ID: "e4", From: "acute", Layer: "shift", Code: "Quote", Kind: "prefix", To: "double"},
			{ID: "e5", From: "double", Layer: "default", Code: "KeyA", Kind: "commit", To: "root", Output: "á̈"},
		},
	}
}

func codes(report *Report) map[string]bool {
	m := map[string]bool{}
	for _, f := range report.Findings {
		m[f.Code] = true
	}
	return m
}

func TestDemoLayoutValid(t *testing.T) {
	rep := ValidateLayout(demoLayout())
	if !rep.Valid {
		t.Fatalf("材料示例布局应合法，实际发现：%+v", rep.Findings)
	}
	if len(rep.Findings) != 0 {
		t.Fatalf("材料示例不应有任何发现，实际：%+v", rep.Findings)
	}
}

func TestDuplicateEdgeRejected(t *testing.T) {
	l := demoLayout()
	l.Edges = append(l.Edges, Edge{
		ID: "e-dup", From: "root", Layer: "default", Code: "Quote",
		Kind: "prefix", To: "acute",
	})
	rep := ValidateLayout(l)
	if rep.Valid {
		t.Fatal("同状态同键两条边必须使 valid=false")
	}
	var dup *Finding
	for i := range rep.Findings {
		if rep.Findings[i].Code == "duplicate-edge" {
			dup = &rep.Findings[i]
		}
	}
	if dup == nil {
		t.Fatalf("缺少 duplicate-edge 发现：%+v", rep.Findings)
	}
	if dup.Severity != "error" {
		t.Fatalf("duplicate-edge 应为 error，得到 %q", dup.Severity)
	}
	if dup.Extra["stateId"] != "root" || dup.Extra["keyCode"] != "Quote" {
		t.Fatalf("duplicate-edge 定位信息错误：%+v", dup.Extra)
	}
}

func TestUnreachableStateDetected(t *testing.T) {
	l := demoLayout()
	l.States = append(l.States, State{ID: "ghost", Name: "幽灵"})
	rep := ValidateLayout(l)
	if !rep.Valid {
		t.Fatalf("仅不可达状态应为 warning，不应使 valid=false：%+v", rep.Findings)
	}
	found := false
	for _, f := range rep.Findings {
		if f.Code == "unreachable-state" && f.Severity == "warning" && f.Extra["stateId"] == "ghost" {
			found = true
		}
	}
	if !found {
		t.Fatalf("应报告 ghost 为 unreachable-state warning：%+v", rep.Findings)
	}
}

func TestDeadCycleDetectedAndLiveCycleAccepted(t *testing.T) {
	cycle := &Layout{
		Format: "deadkey-layout/1",
		Layers: baseLayers(),
		States: []State{
			{ID: "root", Root: true},
			{ID: "a", Fallback: "a?"},
			{ID: "b", Fallback: "b?"},
		},
		Edges: []Edge{
			{ID: "e-r-a", From: "root", Layer: "default", Code: "Quote", Kind: "prefix", To: "a"},
			{ID: "e-a-b", From: "a", Layer: "default", Code: "KeyA", Kind: "prefix", To: "b"},
			{ID: "e-b-a", From: "b", Layer: "default", Code: "KeyB", Kind: "prefix", To: "a"},
		},
	}
	rep := ValidateLayout(cycle)
	if rep.Valid {
		t.Fatal("无提交出口的环必须使 valid=false")
	}
	if !codes(rep)["dead-cycle"] {
		t.Fatalf("应报告 dead-cycle：%+v", rep.Findings)
	}

	// 给环加上可达的 commit 出口后应通过。
	cycle.Edges = append(cycle.Edges, Edge{
		ID: "e-b-c", From: "b", Layer: "default", Code: "KeyC", Kind: "commit", To: "root", Output: "c",
	})
	rep2 := ValidateLayout(cycle)
	if !rep2.Valid {
		t.Fatalf("环有提交出口后应合法：%+v", rep2.Findings)
	}
	for _, f := range rep2.Findings {
		if f.Code == "dead-cycle" {
			t.Fatal("有提交出口的环不应报 dead-cycle")
		}
	}
}

func TestDanglingAndMissingRoot(t *testing.T) {
	l := demoLayout()
	l.Edges[0].To = "does-not-exist"
	rep := ValidateLayout(l)
	if rep.Valid || !codes(rep)["dangling-edge"] {
		t.Fatalf("悬空目标应被拒绝：%+v", rep.Findings)
	}

	noRoot := &Layout{Layers: baseLayers(), States: []State{{ID: "x"}}, Edges: nil}
	rep2 := ValidateLayout(noRoot)
	if rep2.Valid || !codes(rep2)["missing-root"] {
		t.Fatalf("缺少根状态应报错：%+v", rep2.Findings)
	}
}

func TestValidateHTTPEndpoint(t *testing.T) {
	// 直接调用 handler + ResponseRecorder，不绑定真实端口（沙箱可能禁止 listen）。
	call := func(body string) *httptest.ResponseRecorder {
		req := httptest.NewRequest(http.MethodPost, "/api/validate", strings.NewReader(body))
		rec := httptest.NewRecorder()
		validateHandler(rec, req)
		return rec
	}

	body, _ := json.Marshal(demoLayout())
	rec := call(string(body))
	if rec.Code != http.StatusOK {
		t.Fatalf("状态码 = %d，body=%s", rec.Code, rec.Body.String())
	}
	var report Report
	if err := json.NewDecoder(rec.Body).Decode(&report); err != nil {
		t.Fatal(err)
	}
	if !report.Valid {
		t.Fatalf("API 对示例布局应返回 valid=true：%+v", report.Findings)
	}

	// 非法 JSON 返回 400 与 bad-json。
	bad := call("{not json")
	if bad.Code != http.StatusBadRequest {
		t.Fatalf("非法 JSON 状态码 = %d，期望 400", bad.Code)
	}
	var badReport Report
	if err := json.NewDecoder(bad.Body).Decode(&badReport); err != nil {
		t.Fatal(err)
	}
	if badReport.Valid || !codes(&badReport)["bad-json"] {
		t.Fatalf("非法 JSON 应返回 valid=false 与 bad-json：%+v", badReport.Findings)
	}

	// 重复边经 HTTP 链路返回 valid=false 与 duplicate-edge。
	dup := demoLayout()
	dup.Edges = append(dup.Edges, Edge{
		ID: "e-dup", From: "root", Layer: "default", Code: "Quote", Kind: "prefix", To: "acute",
	})
	dupBody, _ := json.Marshal(dup)
	dupRec := call(string(dupBody))
	var dupReport Report
	if err := json.NewDecoder(dupRec.Body).Decode(&dupReport); err != nil {
		t.Fatal(err)
	}
	if dupReport.Valid || !codes(&dupReport)["duplicate-edge"] {
		t.Fatalf("HTTP 链路应检出 duplicate-edge：%+v", dupReport.Findings)
	}
}
