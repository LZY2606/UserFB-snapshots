package wiz

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"testing/fstest"
	"time"
)

func testConfig(t *testing.T) Config {
	t.Helper()
	return Config{Root: t.TempDir(), PackageArg: filepath.Join("..", "..", "materials"), StepDelay: 0}
}

func waitStatus(t *testing.T, eng *Engine, want ...RunStatus) *Run {
	t.Helper()
	deadline := time.Now().Add(10 * time.Second)
	for time.Now().Before(deadline) {
		st := eng.State()
		if st.Current != nil {
			for _, w := range want {
				if st.Current.Status == w {
					return st.Current
				}
			}
		}
		time.Sleep(5 * time.Millisecond)
	}
	st := eng.State()
	if st.Current != nil {
		t.Fatalf("运行未进入 %v，实际 %s (reason=%s)", want, st.Current.Status, st.Current.Reason)
	}
	t.Fatalf("没有当前运行")
	return nil
}

func TestSafeJoinConfinement(t *testing.T) {
	base := t.TempDir()
	if _, err := SafeJoin(base, "../escape"); err == nil {
		t.Fatal("父目录逃逸必须被拒绝")
	}
	if _, err := SafeJoin(base, "/etc/passwd"); err == nil {
		t.Fatal("绝对路径必须被拒绝")
	}
	p, err := SafeJoin(base, "a/b/c.txt")
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(p, base) {
		t.Fatalf("结果越界: %s", p)
	}
	l, err := NewLayout(filepath.Join(t.TempDir(), "root"))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := l.TargetJoin("../../x"); err == nil {
		t.Fatal("TargetJoin 必须阻止 .. 逃逸")
	}
}

func TestValidateRootRejectsSystemDir(t *testing.T) {
	if err := ValidateRoot("/"); err == nil {
		t.Fatal("根目录必须被拒绝")
	}
	if err := ValidateRoot("/usr/bin"); err == nil {
		t.Fatal("系统目录必须被拒绝")
	}
	if err := ValidateRoot(t.TempDir()); err != nil {
		t.Fatalf("临时目录应允许: %v", err)
	}
}

func TestMaterialsPackageVerified(t *testing.T) {
	pkg, err := LoadPackage(filepath.Join("..", "..", "materials"))
	if err != nil {
		t.Fatal(err)
	}
	if !pkg.AllVerified || len(pkg.Entries) != 2 {
		t.Fatalf("材料包应校验通过且含 2 个文件: %+v", pkg)
	}
	rels := map[string]bool{}
	for _, e := range pkg.Entries {
		rels[e.InstallRel] = true
	}
	if !rels["cases.json"] || !rels["requirements.md"] {
		t.Fatalf("安装相对路径映射错误: %v", rels)
	}
}

func TestNormalScenarioRollsBackBytesModeAndDir(t *testing.T) {
	eng, err := NewEngine(testConfig(t))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := eng.StartRun(StartRequest{Mode: "scenario", Scenario: ScenarioNormal, Seed: true}); err != nil {
		t.Fatal(err)
	}
	run := waitStatus(t, eng, RunRolledBack, RunRollbackConflict)
	if run.Status != RunRolledBack || len(run.Conflicts) != 0 {
		t.Fatalf("应无冲突回滚，status=%s conflicts=%d", run.Status, len(run.Conflicts))
	}
	root := eng.L.Root
	cfg := filepath.Join(root, "target", "cfg")
	b, err := os.ReadFile(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if string(b) != "old" {
		t.Fatalf("cfg 字节应为 old，实际 %q", b)
	}
	if info, _ := os.Stat(cfg); info.Mode().Perm() != 0o640 {
		t.Fatalf("权限应恢复 0640，实际 %o", info.Mode().Perm())
	}
	if info, err := os.Stat(filepath.Join(root, "target", "existing-app-dir")); err != nil || !info.IsDir() {
		t.Fatalf("原存在目录必须保留: %v", err)
	}
	if b, _ := os.ReadFile(filepath.Join(root, "target", "existing-app-dir", "keep.txt")); string(b) != "keep" {
		t.Fatalf("原目录文件内容异常: %q", b)
	}
	// Journal must contain the full compensating trail.
	evs, err := ReadJournal(eng.L.Journal)
	if err != nil {
		t.Fatal(err)
	}
	var sawRestore, sawTerminal bool
	for _, ev := range evs {
		if ev.Type == EvStepRollback && ev.StepID == "write-cfg" && strings.Contains(string(ev.Data), `"rollback":"restored"`) {
			sawRestore = true
		}
		if ev.Type == EvTerminal && strings.Contains(string(ev.Data), "rolled-back") {
			sawTerminal = true
		}
	}
	if !sawRestore || !sawTerminal {
		t.Fatalf("日志缺少恢复/终态事件 restore=%v terminal=%v", sawRestore, sawTerminal)
	}
}

func TestCounterexampleConflictKeepsExternalV2(t *testing.T) {
	eng, err := NewEngine(testConfig(t))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := eng.StartRun(StartRequest{Mode: "scenario", Scenario: ScenarioCounterexample, Seed: true}); err != nil {
		t.Fatal(err)
	}
	waitStatus(t, eng, RunCompleted)
	target := filepath.Join(eng.L.Target, "newfile")
	if b, _ := os.ReadFile(target); string(b) != "v1" {
		t.Fatalf("安装应写入 v1，实际 %q", b)
	}
	if _, err := eng.ExternalModify(ExternalModifyRequest{StepID: "write-newfile", RelPath: "newfile", Content: "v2"}); err != nil {
		t.Fatal(err)
	}
	if _, err := eng.Resume(ResumeRequest{Action: "rollback"}); err != nil {
		t.Fatal(err)
	}
	run := waitStatus(t, eng, RunRollbackConflict, RunRolledBack)
	if run.Status != RunRollbackConflict {
		t.Fatalf("应有冲突状态，实际 %s", run.Status)
	}
	if b, _ := os.ReadFile(target); string(b) != "v2" {
		t.Fatalf("外部修改 v2 必须保留，实际 %q", b)
	}
	if len(run.Conflicts) != 1 || !run.Conflicts[0].Preserved {
		t.Fatalf("应记录 1 个 preserved 冲突: %+v", run.Conflicts)
	}
	cv, err := eng.Compare(run.ID, "write-newfile")
	if err != nil {
		t.Fatal(err)
	}
	if cv.Current.Text != "v2" || cv.Installed.Text != "v1" || cv.Conflict == nil {
		t.Fatalf("对照视图数据错误: %+v", cv)
	}
}

func TestRecoveryReplayAndContinue(t *testing.T) {
	root := t.TempDir()
	cfg := Config{Root: root, PackageArg: filepath.Join("..", "..", "materials"), StepDelay: 0}
	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatal(err)
	}
	// Simulate interruption right after step2 (engine stops without terminal).
	if _, err := eng.StartRun(StartRequest{Mode: "scenario", Scenario: ScenarioRecovery, Seed: true, InterruptAfterStep: "step2"}); err != nil {
		t.Fatal(err)
	}
	waitStatus(t, eng, RunInterrupted)
	if b, _ := os.ReadFile(filepath.Join(root, "target", "cfg")); string(b) != "step2-new" {
		t.Fatalf("中断前 step2 内容异常: %q", b)
	}

	// "Restart" the engine from the journal on the same root.
	st, err := eng.RestartEngine()
	if err != nil {
		t.Fatal(err)
	}
	if st.Recovered == nil || st.Recovered.Status != RunInterrupted {
		t.Fatalf("应恢复出中断运行: %+v", st.Recovered)
	}
	done := map[string]bool{}
	for _, s := range st.Recovered.Plan.Steps {
		if s.Status == StatusDone {
			done[s.ID] = true
		}
	}
	if !done["step1"] || !done["step2"] || len(done) != 2 {
		t.Fatalf("日志应只识别 step1/step2 完成: %v", done)
	}

	if _, err := eng.Resume(ResumeRequest{Action: "continue"}); err != nil {
		t.Fatal(err)
	}
	run := waitStatus(t, eng, RunCompleted)
	if run.Status != RunCompleted {
		t.Fatalf("恢复继续后应完成: %s", run.Status)
	}
	evs, _ := ReadJournal(eng.L.Journal)
	nStep2Done := 0
	var skips []string
	for _, ev := range evs {
		if ev.Type == EvStepDone && ev.StepID == "step2" {
			nStep2Done++
		}
		if ev.Type == EvResumeSkip {
			skips = append(skips, ev.StepID)
		}
	}
	if nStep2Done != 1 {
		t.Fatalf("step2 不应重复执行，step-done 次数=%d", nStep2Done)
	}
	if len(skips) != 2 {
		t.Fatalf("应有 step1/step2 跳过记录，实际 %v", skips)
	}
	backups, _ := filepath.Glob(filepath.Join(root, "state", "backups", "*", "step2-cfg.bin"))
	if len(backups) != 1 {
		t.Fatalf("应只有一个 step2 备份文件，实际 %v", backups)
	}
	if b, _ := os.ReadFile(backups[0]); string(b) != "old-recovery" {
		t.Fatalf("step2 备份必须保留 old-recovery，实际 %q", b)
	}
}

func TestPackagePlanSuccessAndFailureRollback(t *testing.T) {
	// ---- Success path on the seeded package demo state ----
	eng, err := NewEngine(testConfig(t))
	if err != nil {
		t.Fatal(err)
	}
	run, err := eng.StartRun(StartRequest{Mode: "package", Seed: true})
	if err != nil {
		t.Fatal(err)
	}
	if run.Plan == nil || len(run.Plan.Steps) != 5 {
		t.Fatalf("包计划应有 5 步，实际 %d", len(run.Plan.Steps))
	}
	byID := map[string]*Action{}
	for _, st := range run.Plan.Steps {
		byID[st.ID] = st
	}
	if byID["pkg-cases.json"].Kind != KindOverwrite {
		t.Fatalf("种子旧 cases.json 应分类为覆盖，实际 %s", byID["pkg-cases.json"].Kind)
	}
	if byID["pkg-requirements.md"].Kind != KindWriteNew {
		t.Fatalf("requirements.md 应分类为新建，实际 %s", byID["pkg-requirements.md"].Kind)
	}
	if byID["gen-app-config"].Kind != KindConfig {
		t.Fatalf("app.json 应为生成配置，实际 %s", byID["gen-app-config"].Kind)
	}
	waitStatus(t, eng, RunCompleted)

	wantCases, _ := os.ReadFile(filepath.Join("..", "..", "materials", "cases.json"))
	wantReq, _ := os.ReadFile(filepath.Join("..", "..", "materials", "requirements.md"))
	if got, _ := os.ReadFile(filepath.Join(eng.L.Target, "cases.json")); string(got) != string(wantCases) {
		t.Fatal("安装后 cases.json 应等于材料字节")
	}
	if got, _ := os.ReadFile(filepath.Join(eng.L.Target, "requirements.md")); string(got) != string(wantReq) {
		t.Fatal("安装后 requirements.md 应等于材料字节")
	}
	if _, err := os.Stat(filepath.Join(eng.L.Target, "config", "app.json")); err != nil {
		t.Fatalf("生成配置应存在: %v", err)
	}
	if info, err := os.Stat(filepath.Join(eng.L.Target, "app")); err != nil || !info.IsDir() {
		t.Fatalf("新建 app/ 目录应存在: %v", err)
	}
	pkgBins, _ := filepath.Glob(filepath.Join(eng.L.Backups, "*", "pkg-cases.json-*.bin"))
	if len(pkgBins) != 1 {
		t.Fatalf("覆盖 cases.json 应有一份备份，实际 %v", pkgBins)
	}
	if b, _ := os.ReadFile(pkgBins[0]); !strings.Contains(string(b), `"version":"0.9.0"`) {
		t.Fatalf("备份应是播种的旧 cases.json，实际 %q", b)
	}

	// ---- Failure injected at gen-app-config: reverse rollback of the package ----
	eng2, err := NewEngine(testConfig(t))
	if err != nil {
		t.Fatal(err)
	}
	if _, err := eng2.StartRun(StartRequest{Mode: "package", Seed: true, FailStepID: "gen-app-config"}); err != nil {
		t.Fatal(err)
	}
	r2 := waitStatus(t, eng2, RunRolledBack, RunRollbackConflict)
	if r2.Status != RunRolledBack || len(r2.Conflicts) != 0 {
		t.Fatalf("包流程失败应无冲突回滚: %s %+v", r2.Status, r2.Conflicts)
	}
	cases := filepath.Join(eng2.L.Target, "cases.json")
	if b, _ := os.ReadFile(cases); !strings.Contains(string(b), `"version":"0.9.0"`) {
		t.Fatalf("回滚后 cases.json 应恢复播种旧字节，实际 %q", b)
	}
	if info, _ := os.Stat(cases); info.Mode().Perm() != 0o640 {
		t.Fatalf("回滚后 cases.json 权限应恢复 0640，实际 %o", info.Mode().Perm())
	}
	if _, err := os.Stat(filepath.Join(eng2.L.Target, "requirements.md")); !os.IsNotExist(err) {
		t.Fatal("新建的 requirements.md 回滚后应删除")
	}
	if _, err := os.Stat(filepath.Join(eng2.L.Target, "config", "app.json")); !os.IsNotExist(err) {
		t.Fatal("未完成的生成配置不应留下")
	}
	if b, _ := os.ReadFile(filepath.Join(eng2.L.Target, "config", "legacy.ini")); string(b) != "[legacy]\nkeep=true\n" {
		t.Fatalf("已存在 config/ 目录及其 legacy.ini 必须保留: %q", b)
	}
	if _, err := os.Stat(filepath.Join(eng2.L.Target, "app")); !os.IsNotExist(err) {
		t.Fatal("故障点之后的 mkdir-app 不应执行，app/ 不应存在")
	}
}

func TestHTTPHandlersAndEmbeddedUI(t *testing.T) {
	eng, err := NewEngine(testConfig(t))
	if err != nil {
		t.Fatal(err)
	}
	webFS := fstest.MapFS{
		"index.html": &fstest.MapFile{Data: []byte("<html><title>IW</title></html>")},
	}
	srv := NewServer(eng, webFS)

	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/", nil)
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), "IW") {
		t.Fatalf("嵌入式 UI 应可经文件服务器返回: code=%d body=%s", rec.Code, rec.Body.String())
	}

	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/api/health", nil)
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), `"ok":true`) {
		t.Fatalf("health 异常: %d %s", rec.Code, rec.Body.String())
	}

	body := `{"mode":"scenario","scenario":"normal","seed":true}`
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodPost, "/api/runs", strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != 202 {
		t.Fatalf("start 应返回 202: %d %s", rec.Code, rec.Body.String())
	}
	waitStatus(t, eng, RunRolledBack)

	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/api/state", nil)
	srv.Handler().ServeHTTP(rec, req)
	if rec.Code != 200 {
		t.Fatalf("state 异常: %d", rec.Code)
	}
	var decoded struct {
		State StateDTO `json:"state"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &decoded); err != nil {
		t.Fatal(err)
	}
	if decoded.State.Current == nil || decoded.State.Current.Status != RunRolledBack {
		t.Fatalf("HTTP state 未反映回滚: %+v", decoded.State.Current)
	}
}
