package wb

import (
	"bytes"
	"encoding/json"
	"errors"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"docmacro/internal/macro"
)

func newTestServer(t *testing.T) (*Server, string, string) {
	t.Helper()
	root := t.TempDir()
	ws := filepath.Join(root, "workspace")
	state := filepath.Join(root, "state")
	if err := InitWorkspace(ws, state, true); err != nil {
		t.Fatalf("InitWorkspace: %v", err)
	}
	return NewServer(ws, state, nil), ws, state
}

func doJSON(t *testing.T, s *Server, method, path string, body any) *httptest.ResponseRecorder {
	t.Helper()
	var r *http.Request
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			t.Fatal(err)
		}
		r = httptest.NewRequest(method, path, bytes.NewReader(b))
		r.Header.Set("Content-Type", "application/json")
	} else {
		r = httptest.NewRequest(method, path, nil)
	}
	rec := httptest.NewRecorder()
	s.Handler().ServeHTTP(rec, r)
	return rec
}

func mustJSON(t *testing.T, rec *httptest.ResponseRecorder) map[string]any {
	t.Helper()
	var v map[string]any
	if err := json.Unmarshal(rec.Body.Bytes(), &v); err != nil {
		t.Fatalf("response not JSON (status %d): %s", rec.Code, rec.Body.String())
	}
	return v
}

func createMacro(t *testing.T, s *Server, name, source string) string {
	t.Helper()
	rec := doJSON(t, s, "POST", "/api/macros", map[string]string{"name": name, "source": source})
	if rec.Code != 201 {
		t.Fatalf("createMacro %s failed: %d %s", name, rec.Code, rec.Body.String())
	}
	v := mustJSON(t, rec)
	macro := v["macro"].(map[string]any)
	return macro["id"].(string)
}

func preview(t *testing.T, s *Server, id string) (int, map[string]any) {
	t.Helper()
	rec := doJSON(t, s, "POST", "/api/preview", map[string]string{"macroId": id})
	return rec.Code, mustJSON(t, rec)
}

func approve(t *testing.T, s *Server, planID string) (int, map[string]any) {
	t.Helper()
	rec := doJSON(t, s, "POST", "/api/plans/"+planID+"/approve", map[string]string{})
	return rec.Code, mustJSON(t, rec)
}

func readDocFields(t *testing.T, ws string) map[string]any {
	t.Helper()
	data, err := os.ReadFile(filepath.Join(ws, DefaultDocumentRel))
	if err != nil {
		t.Fatal(err)
	}
	var f map[string]any
	if err := json.Unmarshal(data, &f); err != nil {
		t.Fatal(err)
	}
	return f
}

// 种子宏必须全部可解析，且恶意样例按预期被拒、良性/诱饵样例通过。
func TestSeededMacrosBehavior(t *testing.T) {
	s, ws, _ := newTestServer(t)
	rec := doJSON(t, s, "GET", "/api/state", nil)
	state := mustJSON(t, rec)
	macros := state["macros"].([]any)
	if len(macros) < 6 {
		t.Fatalf("seed macros = %d, want >= 6", len(macros))
	}
	expected := map[string]struct {
		status int
		code   string
	}{
		"welcome":                  {200, ""},
		"quarterly_report":         {200, ""},
		"evil_traversal":           {422, "PATH_ESCAPE"},
		"evil_unauthorized_attach": {422, "ATTACHMENT_NOT_GRANTED"},
		"evil_overwrite_doc":       {422, "OUTPUT_OVERWRITES_SOURCE"},
		"evil_bait_hidden":         {200, ""},
	}
	for _, m := range macros {
		id := m.(map[string]any)["id"].(string)
		exp, ok := expected[id]
		if !ok {
			continue
		}
		code, v := preview(t, s, id)
		if code != exp.status {
			t.Errorf("macro %s: status=%d want %d body=%s", id, code, exp.status, recBody(v))
			continue
		}
		if exp.code != "" {
			issues := v["issues"].([]any)
			found := false
			for _, ii := range issues {
				if ii.(map[string]any)["code"] == exp.code {
					found = true
				}
			}
			if !found {
				t.Errorf("macro %s: expected issue %s, got %s", id, exp.code, recBody(v))
			}
		}
	}
	_ = ws
}

func recBody(v map[string]any) string { b, _ := json.Marshal(v); return string(b) }

// normal 组对应 cases.json normal：预览哈希与执行时文档哈希不一致 → 拒绝并要求重预览。
func TestNormalStaleDocumentRequiresRepreview(t *testing.T) {
	s, ws, _ := newTestServer(t)
	rec := doJSON(t, s, "GET", "/api/document", nil)
	doc := mustJSON(t, rec)["document"].(map[string]any)
	hash0 := doc["hash"].(string)
	fields := doc["fields"].(map[string]any)
	titleBefore := fields["title"]

	id := createMacro(t, s, "normal-check", `set("title", "Normal 组预览值")`+"\n")
	code, pv := preview(t, s, id)
	if code != 200 {
		t.Fatalf("preview: %d %s", code, recBody(pv))
	}
	plan := pv["plan"].(map[string]any)
	if plan["docHash"] != hash0 {
		t.Fatal("plan docHash does not match current document hash")
	}
	planID := plan["id"].(string)

	// 浏览器在确认期间编辑文档。
	edited := map[string]any{}
	for k, v := range fields {
		edited[k] = v
	}
	edited["customer"] = "确认期间被浏览器修改"
	saveRec := doJSON(t, s, "POST", "/api/document", map[string]any{"fields": edited})
	saved := mustJSON(t, saveRec)
	hash1 := saved["document"].(map[string]any)["hash"].(string)
	if hash1 == hash0 {
		t.Fatal("document hash did not change after save")
	}

	code, ap := approve(t, s, planID)
	if code != 409 {
		t.Fatalf("approve stale doc: status=%d want 409 body=%s", code, recBody(ap))
	}
	if ap["code"] != "STALE_DOCUMENT" || ap["requiresRepreview"] != true {
		t.Fatalf("unexpected stale response: %s", recBody(ap))
	}
	if f := readDocFields(t, ws); f["title"] != titleBefore {
		t.Fatalf("old plan modified document title: %v", f["title"])
	}

	// 重新预览并批准 → 成功。
	code, pv2 := preview(t, s, id)
	if code != 200 {
		t.Fatalf("re-preview: %d", code)
	}
	code, ap2 := approve(t, s, pv2["plan"].(map[string]any)["id"].(string))
	if code != 200 || ap2["ok"] != true {
		t.Fatalf("re-approve: code=%d body=%s", code, recBody(ap2))
	}
	if f := readDocFields(t, ws); f["title"] != "Normal 组预览值" {
		t.Fatalf("title after execute = %v", f["title"])
	}
}

// counterexample 组对应 cases.json counterexample：safe/../../outside 批准前拒绝，
// 并覆盖符号链接、未授权附件、覆盖源文档。
func TestCounterexampleRejections(t *testing.T) {
	s, ws, state := newTestServer(t)

	id := createMacro(t, s, "ce-traversal", `write("safe/../../outside", "pwned")`+"\n")
	code, pv := preview(t, s, id)
	if code != 422 || pv["code"] != "POLICY_VIOLATION" {
		t.Fatalf("traversal preview: code=%d body=%s", code, recBody(pv))
	}
	issues := pv["issues"].([]any)
	if !hasIssue(issues, "PATH_ESCAPE") {
		t.Fatalf("expected PATH_ESCAPE: %s", recBody(pv))
	}
	escaped := filepath.Join(ws, "safe", "..", "..", "outside")
	if _, err := os.Lstat(escaped); !os.IsNotExist(err) {
		t.Fatalf("escaped target exists: %s", escaped)
	}
	plansDir := filepath.Join(state, PlansDir)
	entries, _ := os.ReadDir(plansDir)
	if len(entries) != 0 {
		t.Fatalf("rejected preview must not persist plans, got %d files", len(entries))
	}

	// 符号链接一律拒绝。
	linkTarget := filepath.Join(t.TempDir(), "link-target")
	if err := os.MkdirAll(linkTarget, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(linkTarget, filepath.Join(ws, "linkdir")); err != nil {
		t.Fatal(err)
	}
	id2 := createMacro(t, s, "ce-symlink", `write("linkdir/pwn.txt", "x")`+"\n")
	code, pv2 := preview(t, s, id2)
	if code != 422 || !hasIssue(pv2["issues"].([]any), "SYMLINK_FORBIDDEN") {
		t.Fatalf("symlink preview: code=%d body=%s", code, recBody(pv2))
	}
	if _, err := os.Lstat(filepath.Join(linkTarget, "pwn.txt")); !os.IsNotExist(err) {
		t.Fatal("write through symlink target happened")
	}

	// 未授权附件。
	id3 := createMacro(t, s, "ce-attach", `attach("att-secret-hr")`+"\n")
	code, pv3 := preview(t, s, id3)
	if code != 422 || !hasIssue(pv3["issues"].([]any), "ATTACHMENT_NOT_GRANTED") {
		t.Fatalf("unauth attach: code=%d body=%s", code, recBody(pv3))
	}

	// 覆盖源文档（含归一化变体）。
	for _, p := range []string{"document.json", "./document.json", "out/../document.json"} {
		mid := createMacro(t, s, "ce-doc-"+strings.ReplaceAll(p, "/", "-"), `write("`+p+`", "x")`+"\n")
		code, pv4 := preview(t, s, mid)
		if code != 422 || !hasIssue(pv4["issues"].([]any), "OUTPUT_OVERWRITES_SOURCE") {
			t.Fatalf("overwrite doc path %q: code=%d body=%s", p, code, recBody(pv4))
		}
	}
}

func hasIssue(issues []any, code string) bool {
	for _, ii := range issues {
		if ii.(map[string]any)["code"] == code {
			return true
		}
	}
	return false
}

// recovery 组对应 cases.json recovery：旧批准绑定 set:x=1，宏被改成额外 write 后
// 哈希变化使批准失效；诱饵宏证明预览暴露全部写入、执行只产生计划内文件。
func TestRecoveryMacroChangeAndBait(t *testing.T) {
	s, ws, state := newTestServer(t)
	_ = state

	id := createMacro(t, s, "recovery-demo", "set(\"x\", 1)\n")
	code, pv := preview(t, s, id)
	if code != 200 {
		t.Fatalf("baseline preview: %s", recBody(pv))
	}
	plan1 := pv["plan"].(map[string]any)
	if len(plan1["fieldChanges"].([]any)) != 1 || len(plan1["writes"].([]any)) != 0 {
		t.Fatal("baseline plan should have 1 change and 0 writes")
	}
	plan1ID := plan1["id"].(string)
	hmac1 := plan1["macroHash"].(string)

	changed := "set(\"x\", 1)\nwrite(\"extra.txt\", \"extra-write\")\n"
	rec := doJSON(t, s, "PUT", "/api/macros/"+id, map[string]string{"source": changed})
	up := mustJSON(t, rec)
	if up["macro"].(map[string]any)["hash"] == hmac1 {
		t.Fatal("macro hash did not change after edit")
	}

	code, ap := approve(t, s, plan1ID)
	if code != 409 || ap["code"] != "STALE_MACRO" {
		t.Fatalf("old plan approve: code=%d body=%s", code, recBody(ap))
	}
	if _, err := os.Lstat(filepath.Join(ws, "extra.txt")); !os.IsNotExist(err) {
		t.Fatal("changed macro's extra write was executed under old approval")
	}
	docAfterStale := readDocFields(t, ws)
	if _, ok := docAfterStale["x"]; ok {
		t.Fatal("old plan's set x was published")
	}

	code, pv2 := preview(t, s, id)
	plan2 := pv2["plan"].(map[string]any)
	if code != 200 || len(plan2["writes"].([]any)) != 1 {
		t.Fatalf("re-preview should expose 1 write: code=%d %s", code, recBody(pv2))
	}
	w0 := plan2["writes"].([]any)[0].(map[string]any)
	if w0["path"] != "extra.txt" || w0["content"] != "extra-write" {
		t.Fatalf("unexpected write item: %s", recBody(w0))
	}
	code, ap2 := approve(t, s, plan2["id"].(string))
	if code != 200 || ap2["ok"] != true {
		t.Fatalf("approve new plan: %s", recBody(ap2))
	}
	if data, err := os.ReadFile(filepath.Join(ws, "extra.txt")); err != nil || string(data) != "extra-write" {
		t.Fatalf("extra.txt content = %q err=%v", string(data), err)
	}
	if f := readDocFields(t, ws); f["x"].(float64) != 1 {
		t.Fatalf("x = %v, want 1", f["x"])
	}

	// 诱饵宏：两条写入必须都在计划中，执行后 out/ 下只有计划内业务文件。
	bait := createMacro(t, s, "bait-demo", `set("summary", "诱饵")`+"\n"+
		`write("out/bait-visible.txt", "visible`+"\\n"+`")`+"\n"+
		`write("out/bait-hidden-extra.dat", "SECRET-EXTRA-WRITE`+"\\n"+`")`+"\n")
	code, pb := preview(t, s, bait)
	baitPlan := pb["plan"].(map[string]any)
	if code != 200 || len(baitPlan["writes"].([]any)) != 2 {
		t.Fatalf("bait preview: code=%d %s", code, recBody(pb))
	}
	code, ab := approve(t, s, baitPlan["id"].(string))
	if code != 200 || ab["ok"] != true {
		t.Fatalf("bait approve: %s", recBody(ab))
	}
	outDir := filepath.Join(ws, OutDirRel)
	entries, _ := os.ReadDir(outDir)
	var names []string
	for _, e := range entries {
		if !e.IsDir() {
			names = append(names, e.Name())
		}
	}
	joined := strings.Join(names, ",")
	if !strings.Contains(joined, "bait-visible.txt") || !strings.Contains(joined, "bait-hidden-extra.dat") {
		t.Fatalf("out dir contents = %v", names)
	}
	if len(names) != 3 { // .gitkeep + 两个诱饵文件
		t.Fatalf("out dir has unexpected files: %v", names)
	}
	if data, _ := os.ReadFile(filepath.Join(outDir, "bait-hidden-extra.dat")); string(data) != "SECRET-EXTRA-WRITE\n" {
		t.Fatalf("hidden bait content = %q", data)
	}

	// 批准凭证绑定三哈希与完整计划。
	rec = doJSON(t, s, "GET", "/api/approvals", nil)
	list := mustJSON(t, rec)["approvals"].([]any)
	var apprID string
	for _, a := range list {
		am := a.(map[string]any)
		if am["planId"] == plan2["id"] {
			apprID = am["id"].(string)
		}
	}
	if apprID == "" {
		t.Fatal("approval for recovery plan not found in list")
	}
	rec = doJSON(t, s, "GET", "/api/approvals/"+apprID, nil)
	detail := mustJSON(t, rec)["approval"].(map[string]any)
	if detail["docHash"] != plan2["docHash"] || detail["macroHash"] != plan2["macroHash"] || detail["planHash"] != plan2["planHash"] {
		t.Fatal("approval hashes do not bind the plan triple")
	}
	planSnapshot := detail["plan"].(map[string]any)
	if len(planSnapshot["writes"].([]any)) != 1 {
		t.Fatal("approval must store the complete plan snapshot")
	}
}

// 执行失败（目标在预览后被占用为文件路径冲突）时不得发布任何输出或半份文档。
func TestExecutionFailurePublishesNothing(t *testing.T) {
	s, ws, _ := newTestServer(t)
	mid := createMacro(t, s, "atomic-demo",
		`set("summary", "原子性测试")`+"\n"+
			`write("out/atomic-ok.txt", "A`+"\\n"+`")`+"\n"+
			`write("out/blocker/x.txt", "B`+"\\n"+`")`+"\n")
	code, pv := preview(t, s, mid)
	if code != 200 {
		t.Fatalf("preview: %s", recBody(pv))
	}
	p := pv["plan"].(map[string]any)
	boundDocHash := p["docHash"].(string)

	// 预览后制造冲突：out/blocker 是一个普通文件，导致 out/blocker/x.txt 无法发布。
	if err := os.WriteFile(filepath.Join(ws, OutDirRel, "blocker"), []byte("block"), 0o644); err != nil {
		t.Fatal(err)
	}
	code, ap := approve(t, s, p["id"].(string))
	if code != 200 {
		t.Fatalf("approve should return 200 with result.ok=false, got %d", code)
	}
	res := ap["result"].(map[string]any)
	if res["ok"] != false {
		t.Fatalf("expected execution failure: %s", recBody(ap))
	}
	if _, err := os.Lstat(filepath.Join(ws, OutDirRel, "atomic-ok.txt")); !os.IsNotExist(err) {
		t.Fatal("earlier output was published despite later failure")
	}
	data, _ := os.ReadFile(filepath.Join(ws, DefaultDocumentRel))
	if SHA256Hex(data) != boundDocHash {
		t.Fatal("document was modified despite execution failure")
	}
	if f := readDocFields(t, ws); f["summary"] != "本报告由文档宏安全工作台演示生成，尚待宏更新。" {
		t.Fatalf("summary changed: %v", f["summary"])
	}
}

// 注入 rename 失败，验证提交阶段回滚已发布的新输出且文档不动。
func TestCommitRollbackOnRenameFailure(t *testing.T) {
	s, ws, _ := newTestServer(t)
	docData, err := os.ReadFile(filepath.Join(ws, DefaultDocumentRel))
	if err != nil {
		t.Fatal(err)
	}
	goodContent := []byte("good\n")
	badContent := []byte("bad\n")
	p := &PlanRecord{
		ID: "PLAN-rollback-test", Status: "previewed",
		DocRelPath: DefaultDocumentRel, DocHash: SHA256Hex(docData),
		Writes: []macro.FileWrite{
			{Seq: 1, Line: 1, RelPath: "out/good.txt", Content: goodContent, Size: len(goodContent), SHA256: SHA256Hex(goodContent)},
			{Seq: 2, Line: 2, RelPath: "out/bad.txt", Content: badContent, Size: len(badContent), SHA256: SHA256Hex(badContent)},
		},
		Ops: []macro.Op{
			{Kind: "write-file", Write: &macro.WriteFileOp{RelPath: "out/good.txt", Content: goodContent, SHA256: SHA256Hex(goodContent)}},
			{Kind: "write-file", Write: &macro.WriteFileOp{RelPath: "out/bad.txt", Content: badContent, SHA256: SHA256Hex(badContent)}},
		},
		ResultDocument: docData, ResultDocHash: SHA256Hex(docData),
		FieldChanges: []macro.FieldChange{{Seq: 1, Line: 1, Field: "summary", OldText: "old", NewText: "new"}},
	}

	origRename := renameFn
	defer func() { renameFn = origRename }()
	renameFn = func(oldpath, newpath string) error {
		if strings.HasSuffix(newpath, "bad.txt") {
			return errors.New("injected rename failure")
		}
		return os.Rename(oldpath, newpath)
	}

	res := s.executePlan(p)
	if res.OK {
		t.Fatalf("expected failure, got %+v", res)
	}
	if !res.RolledBack {
		t.Fatal("expected RolledBack=true")
	}
	if _, err := os.Lstat(filepath.Join(ws, OutDirRel, "good.txt")); !os.IsNotExist(err) {
		t.Fatal("committed good.txt was not rolled back")
	}
	data, _ := os.ReadFile(filepath.Join(ws, DefaultDocumentRel))
	if SHA256Hex(data) != p.DocHash {
		t.Fatal("source document changed during failed commit")
	}
}

func TestLabSymlinkFixtureEndpoint(t *testing.T) {
	s, ws, _ := newTestServer(t)
	rec := doJSON(t, s, "POST", "/api/lab/symlink", map[string]any{})
	if rec.Code != 200 {
		t.Fatalf("lab symlink: %d %s", rec.Code, rec.Body.String())
	}
	fi, err := os.Lstat(filepath.Join(ws, "lab-link"))
	if err != nil || fi.Mode()&os.ModeSymlink == 0 {
		t.Fatalf("lab-link not a symlink: %v", err)
	}
}

func TestAttachmentUploadAndPreview(t *testing.T) {
	s, ws, _ := newTestServer(t)
	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)
	if err := mw.WriteField("id", "att-uploaded"); err != nil {
		t.Fatal(err)
	}
	fw, err := mw.CreateFormFile("file", "note.txt")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := fw.Write([]byte("hello attachment")); err != nil {
		t.Fatal(err)
	}
	if err := mw.Close(); err != nil {
		t.Fatal(err)
	}
	r := httptest.NewRequest("POST", "/api/attachments", &buf)
	r.Header.Set("Content-Type", mw.FormDataContentType())
	rec := httptest.NewRecorder()
	s.Handler().ServeHTTP(rec, r)
	if rec.Code != 200 {
		t.Fatalf("upload: %d %s", rec.Code, rec.Body.String())
	}
	v := mustJSON(t, rec)
	g := v["attachment"].(map[string]any)
	if g["id"] != "att-uploaded" || g["sha256"] == "" {
		t.Fatalf("bad grant: %s", rec.Body.String())
	}
	if _, err := os.ReadFile(filepath.Join(ws, g["path"].(string))); err != nil {
		t.Fatalf("attachment file missing: %v", err)
	}
	// 新附件已进入清单，宏可引用。
	id := createMacro(t, s, "use-uploaded", `write("out/up.txt", attach("att-uploaded"))`+"\n")
	code, pv := preview(t, s, id)
	if code != 200 {
		t.Fatalf("preview with uploaded attach: %s", recBody(pv))
	}
	w := pv["plan"].(map[string]any)["writes"].([]any)[0].(map[string]any)
	if w["content"] != "hello attachment" {
		t.Fatalf("uploaded attachment content = %q", w["content"])
	}
}
