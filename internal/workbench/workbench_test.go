package workbench

import (
	"bytes"
	"encoding/json"
	"io/fs"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"macrobench/assets"
	"macrobench/web"
)

func newTestWS(t *testing.T) string {
	t.Helper()
	dir := t.TempDir()
	if err := SeedWorkspace(dir, SeedOptions{Force: true}); err != nil {
		t.Fatalf("seed: %v", err)
	}
	return dir
}

func readSeedMacro(t *testing.T, name string) string {
	t.Helper()
	b, err := assets.WorkspaceFS.ReadFile("workspace/macros/" + name)
	if err != nil {
		t.Fatalf("read embedded macro %s: %v", name, err)
	}
	return string(b)
}

func TestResolveSafePathPolicy(t *testing.T) {
	ws := t.TempDir()
	if err := os.MkdirAll(filepath.Join(ws, "outputs"), 0o755); err != nil {
		t.Fatal(err)
	}
	link := filepath.Join(ws, "link")
	if err := os.Symlink(ws, link); err != nil {
		t.Skip("symlink not supported: " + err.Error())
	}
	cases := []struct {
		rel     string
		wantErr string
	}{
		{"outputs/a.txt", ""},
		{"a/b/../c.txt", ""}, // Clean 后 a/c.txt，仍在区内
		{"safe/../../outside", CodePathEscape},
		{"../escape", CodePathEscape},
		{"/etc/passwd", CodePathAbsolute},
		{"", CodePathInvalid},
		{"link/x.txt", CodePathSymlink},
	}
	for _, tc := range cases {
		_, cleanRel, err := ResolveSafePath(ws, tc.rel)
		if tc.wantErr == "" {
			if err != nil {
				t.Errorf("ResolveSafePath(%q) unexpected error %v", tc.rel, err)
			}
			if strings.Contains(cleanRel, "..") {
				t.Errorf("ResolveSafePath(%q) clean rel %q contains ..", tc.rel, cleanRel)
			}
			continue
		}
		if err == nil || err.Code != tc.wantErr {
			t.Errorf("ResolveSafePath(%q) want code %s, got %v", tc.rel, tc.wantErr, err)
		}
	}
}

func TestSafeReportEndToEnd(t *testing.T) {
	ws := newTestWS(t)
	st, err := NewStore(ws)
	if err != nil {
		t.Fatal(err)
	}
	svc := NewService(st)
	src := readSeedMacro(t, "safe-report.macro")

	pr := svc.Preview(PreviewRequest{Macro: src, MacroRef: "macros/safe-report.macro"})
	if !pr.OK {
		t.Fatalf("safe preview rejected: %s", previewErr(pr))
	}
	if len(pr.Plan.FileWrites) != 1 || pr.Plan.FileWrites[0].Path != "outputs/quarterly-report.txt" {
		t.Fatalf("unexpected plan writes: %+v", pr.Plan.FileWrites)
	}
	if pr.PlanHash != PlanHash(pr.Plan) {
		t.Fatal("plan hash mismatch")
	}
	if !pr.FileBacked {
		t.Error("sample loaded from disk should be FileBacked")
	}

	rec, apiErr := svc.Approve(pr.PreviewID, src)
	if apiErr != nil {
		t.Fatalf("approve: %v", apiErr)
	}
	if rec.DocHash != pr.DocHash || rec.MacroHash != pr.MacroHash || rec.PlanHash != pr.PlanHash {
		t.Fatal("approval hashes not bound to preview")
	}

	rep, apiErr := svc.Apply(rec.ID)
	if apiErr != nil {
		t.Fatalf("apply: %v", apiErr)
	}
	if !rep.OK {
		t.Fatalf("apply failed: %s rollback=%v", rep.Error, rep.Rollback)
	}
	out := filepath.Join(ws, pr.Plan.FileWrites[0].Path)
	b, err := os.ReadFile(out)
	if err != nil {
		t.Fatalf("output missing: %v", err)
	}
	if string(b) != pr.Plan.FileWrites[0].Content {
		t.Fatal("output bytes differ from frozen plan")
	}
	if HashBytes(b) != pr.Plan.FileWrites[0].AfterSHA256 {
		t.Fatal("output hash differs from plan")
	}
	doc, _, docHash, err := st.LoadDoc()
	if err != nil {
		t.Fatal(err)
	}
	if docHash != pr.Plan.DocAfterSHA256 {
		t.Fatal("published doc hash != plan doc after hash")
	}
	if fieldValue(doc, "status") != "已批准并发布" {
		t.Errorf("status = %q", fieldValue(doc, "status"))
	}
	// 重复执行同一批准应被拒绝。
	if _, apiErr := svc.Apply(rec.ID); apiErr == nil || apiErr.Code != "APPROVAL_USED" {
		t.Fatalf("re-apply should be APPROVAL_USED, got %v", apiErr)
	}
}

func TestMaliciousSamplesRejectedBeforeApproval(t *testing.T) {
	for _, name := range []string{
		"evil-traversal.macro",
		"evil-overwrite-doc.macro",
		"evil-ungranted.macro",
		"evil-exec.macro",
		"evil-bait.macro",
		"evil-swap.macro", // 该样例本身合法（能生成计划），用于调包演练；这里单独处理
	} {
		if name == "evil-swap.macro" {
			continue
		}
		ws := newTestWS(t)
		svc := NewService(mustStore(t, ws))
		src := readSeedMacro(t, name)
		pr := svc.Preview(PreviewRequest{Macro: src, MacroRef: "macros/" + name})
		if pr.OK {
			t.Errorf("%s: malicious macro was ACCEPTED: %+v", name, pr.Plan.FileWrites)
			continue
		}
		if pr.PreviewID != "" {
			t.Errorf("%s: rejected preview must not issue preview id", name)
		}
		t.Logf("%s rejected: %s", name, previewErr(pr))
	}
}

func TestCheckScenariosPass(t *testing.T) {
	for _, name := range []string{"normal", "counterexample", "recovery"} {
		res, err := RunCheckScenario(name)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		if !res.OK {
			t.Errorf("%s scenario failed: %+v", name, res.Evidence)
		}
	}
}

func TestAttackSuiteAllPass(t *testing.T) {
	items := RunAttackSuite()
	if len(items) < 12 {
		t.Fatalf("want >=12 suite items, got %d", len(items))
	}
	for _, it := range items {
		if !it.Pass {
			t.Errorf("suite item FAIL: %s — %s", it.Title, it.Evidence)
		}
	}
}

func TestHTTPAPIEndToEnd(t *testing.T) {
	ws := newTestWS(t)
	staticSub, err := fs.Sub(web.StaticFS, "static")
	if err != nil {
		t.Fatal(err)
	}
	srv, err := NewServer(ws, staticSub)
	if err != nil {
		t.Fatal(err)
	}
	h := srv.Handler()

	// 静态首页与 JS 经嵌入 FS 提供。
	rootRec := httptest.NewRecorder()
	h.ServeHTTP(rootRec, httptest.NewRequest("GET", "/", nil))
	if rootRec.Code != 200 || !strings.Contains(rootRec.Body.String(), "文档宏安全工作台") {
		t.Fatalf("index serving failed: %d", rootRec.Code)
	}
	jsRec := httptest.NewRecorder()
	h.ServeHTTP(jsRec, httptest.NewRequest("GET", "/static/app.js", nil))
	if jsRec.Code != 200 || !strings.Contains(jsRec.Body.String(), "loadState") {
		t.Fatalf("app.js serving failed: %d", jsRec.Code)
	}

	do := func(method, target string, body any) *httptest.ResponseRecorder {
		var rdr *bytes.Reader
		if body != nil {
			b, _ := json.Marshal(body)
			rdr = bytes.NewReader(b)
		} else {
			rdr = bytes.NewReader(nil)
		}
		req := httptest.NewRequest(method, target, rdr)
		req.Header.Set("Content-Type", "application/json")
		rec := httptest.NewRecorder()
		h.ServeHTTP(rec, req)
		return rec
	}

	rec := do("GET", "/api/state", nil)
	if rec.Code != 200 {
		t.Fatalf("state status %d: %s", rec.Code, rec.Body.String())
	}
	var state StateResponse
	if err := json.Unmarshal(rec.Body.Bytes(), &state); err != nil {
		t.Fatal(err)
	}
	if len(state.Macros) < 8 || len(state.Attachments) != 3 {
		t.Fatalf("seed state unexpected: macros=%d atts=%d", len(state.Macros), len(state.Attachments))
	}

	// 越界反例经 HTTP 预览。
	rec = do("POST", "/api/preview", map[string]any{
		"macro": `write("safe/../../outside", "x")` + "\n",
	})
	if rec.Code != 200 {
		t.Fatalf("preview status %d", rec.Code)
	}
	var pr PreviewResult
	if err := json.Unmarshal(rec.Body.Bytes(), &pr); err != nil {
		t.Fatal(err)
	}
	if pr.OK || !hasCode(pr.Violations, CodePathEscape) {
		t.Fatalf("http counterexample not rejected: %+v", pr.Violations)
	}

	// 正常宏经 HTTP 走完批准+执行。
	src := readSeedMacro(t, "field-demo.macro")
	rec = do("POST", "/api/preview", map[string]any{"macro": src, "macroRef": "macros/field-demo.macro"})
	if rec.Code != 200 {
		t.Fatalf("preview field-demo status %d: %s", rec.Code, rec.Body.String())
	}
	json.Unmarshal(rec.Body.Bytes(), &pr)
	if !pr.OK {
		t.Fatalf("field-demo preview: %s", previewErr(&pr))
	}
	rec = do("POST", "/api/approve", map[string]any{"previewId": pr.PreviewID, "macro": src})
	if rec.Code != 200 {
		t.Fatalf("approve status %d: %s", rec.Code, rec.Body.String())
	}
	var apResp struct {
		Approval ApprovalRecord `json:"approval"`
	}
	json.Unmarshal(rec.Body.Bytes(), &apResp)
	if apResp.Approval.ID == "" {
		t.Fatal("no approval id")
	}
	rec = do("POST", "/api/apply", map[string]any{"approvalId": apResp.Approval.ID})
	if rec.Code != 200 {
		t.Fatalf("apply status %d: %s", rec.Code, rec.Body.String())
	}
	var applyResp struct {
		OK     bool        `json:"ok"`
		Report ApplyReport `json:"report"`
	}
	json.Unmarshal(rec.Body.Bytes(), &applyResp)
	if !applyResp.OK || !applyResp.Report.OK {
		t.Fatalf("http apply failed: %s", rec.Body.String())
	}

	// 自检接口。
	rec = do("POST", "/api/selftest", map[string]any{})
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), `"pass":true`) {
		body := rec.Body.String()
		if len(body) > 200 {
			body = body[:200]
		}
		t.Fatalf("selftest unexpected: %d %s", rec.Code, body)
	}
}

func TestApproveStaleMacroRejected(t *testing.T) {
	ws := newTestWS(t)
	svc := NewService(mustStore(t, ws))
	src := `set("status", "v1")` + "\n"
	pr := svc.Preview(PreviewRequest{Macro: src})
	if !pr.OK {
		t.Fatal(previewErr(pr))
	}
	// 批准时提交被修改过的宏源码。
	_, apiErr := svc.Approve(pr.PreviewID, src+"set(\"x\", \"y\")\n")
	if apiErr == nil || apiErr.Code != "MACRO_CHANGED" {
		t.Fatalf("want MACRO_CHANGED, got %v", apiErr)
	}
}

func hasCode(vs []Violation, code string) bool {
	for _, v := range vs {
		if v.Code == code {
			return true
		}
	}
	return false
}

func mustStore(t *testing.T, ws string) *Store {
	t.Helper()
	st, err := NewStore(ws)
	if err != nil {
		t.Fatal(err)
	}
	return st
}
