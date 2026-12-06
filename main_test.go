package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func serve(t *testing.T, h http.Handler, path string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, path, nil)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func TestRoutesServeEmbeddedAppAndManuals(t *testing.T) {
	h := routes()

	cases := []struct {
		path      string
		wantCode  int
		wantCTSub string
		wantBody  string
	}{
		{"/", http.StatusOK, "text/html", "手册查找"},
		{"/healthz", http.StatusOK, "text/plain", "ok"},
		{"/api/manuals", http.StatusOK, "application/json", `"id": "projection"`},
		{"/static/app.js", http.StatusOK, "javascript", "CSS.highlights"},
		{"/static/search-core.js", http.StatusOK, "javascript", "projectGrapheme"},
		{"/static/dom-walker.js", http.StatusOK, "javascript", "collectPieces"},
		{"/static/styles.css", http.StatusOK, "text/css", "::highlight(manual-search-hits)"},
		{"/manuals/01-quickstart.html", http.StatusOK, "text/html", `data-search-term="Ctrl+K"`},
		{"/manuals/02-projection.html", http.StatusOK, "text/html", `data-demo-toggle="demo-hidden-tip"`},
		{"/manuals/02-projection.html", http.StatusOK, "text/html", `ca<strong>fe&#769;</strong>`},
		{"/manuals/03-troubleshooting.html", http.StatusOK, "text/html", "contentEditable"},
		{"/manuals/index.json", http.StatusOK, "application/json", "quickstart"},
		{"/does-not-exist", http.StatusNotFound, "", ""},
	}

	for _, tc := range cases {
		rec := serve(t, h, tc.path)
		if rec.Code != tc.wantCode {
			t.Errorf("%s: status = %d, want %d (body %.200s)", tc.path, rec.Code, tc.wantCode, rec.Body.String())
			continue
		}
		if tc.wantCTSub != "" {
			ct := rec.Header().Get("Content-Type")
			if !strings.Contains(ct, tc.wantCTSub) {
				t.Errorf("%s: Content-Type = %q, want substring %q", tc.path, ct, tc.wantCTSub)
			}
		}
		if tc.wantBody != "" && !strings.Contains(rec.Body.String(), tc.wantBody) {
			t.Errorf("%s: body does not contain %q", tc.path, tc.wantBody)
		}
	}
}

func TestManualManifestListsThreeBooks(t *testing.T) {
	h := routes()
	rec := serve(t, h, "/api/manuals")
	var docs []struct {
		ID       string `json:"id"`
		File     string `json:"file"`
		Title    string `json:"title"`
		Subtitle string `json:"subtitle"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &docs); err != nil {
		t.Fatalf("manifest invalid JSON: %v", err)
	}
	if len(docs) != 3 {
		t.Fatalf("expected 3 manuals, got %d", len(docs))
	}
	wantIDs := map[string]bool{"quickstart": false, "projection": false, "troubleshooting": false}
	for _, d := range docs {
		if _, ok := wantIDs[d.ID]; !ok {
			t.Errorf("unexpected manual id %q", d.ID)
			continue
		}
		wantIDs[d.ID] = true
		if d.File == "" || d.Title == "" {
			t.Errorf("manual %q missing file/title", d.ID)
		}
		// 清单里的每个文件都必须确实内嵌并可访问。
		r := serve(t, h, "/manuals/"+d.File)
		if r.Code != http.StatusOK {
			t.Errorf("manual %s (%s) served status %d", d.ID, d.File, r.Code)
		}
	}
	for id, seen := range wantIDs {
		if !seen {
			t.Errorf("manifest missing manual %s", id)
		}
	}
}

func TestManualsContainRequiredDemoScenarios(t *testing.T) {
	h := routes()
	proj := serve(t, h, "/manuals/02-projection.html").Body.String()
	for _, marker := range []string{
		`ca<strong>fe&#769;</strong>`,          // 材料 normal 用例（e + 组合重音分解写法）
		`cafe&#769;`,                     // 分解重音演示片段
		`data-material-case="normal"`,    // 材料用例一键夹具按钮
		`data-material-case="counterexample"`, // 反例一键夹具按钮
		`data-demo-toggle="demo-hidden-tip"`, // 动态隐藏段落按钮
		`id="demo-hidden-tip"`,           // 被隐藏的段落
		`data-search-term="玄鹤"`,         // 隐藏段落专属关键词（在属性中）
		`brown fox`,                      // 跨 strong 边界样本
	} {
		if !strings.Contains(proj, marker) {
			t.Errorf("02-projection.html 缺少演示标记 %q", marker)
		}
	}
	quick := serve(t, h, "/manuals/01-quickstart.html").Body.String()
	if !strings.Contains(quick, `<strong>Ctrl</strong>+<strong>K</strong>`) {
		t.Error("01-quickstart.html 缺少跨 strong 的 Ctrl+K 句子")
	}
	trouble := serve(t, h, "/manuals/03-troubleshooting.html").Body.String()
	if !strings.Contains(trouble, "代际") || !strings.Contains(trouble, "v1") {
		t.Error("03-troubleshooting.html 缺少 recovery 竞态说明")
	}
}
