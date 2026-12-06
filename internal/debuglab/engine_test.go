package debuglab

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"debuglab/web"
)

func globalVal(t *testing.T, s *Session, name string) string {
	t.Helper()
	for _, g := range s.Snapshot().Globals {
		if g.Name == name {
			return g.Value
		}
	}
	t.Fatalf("全局变量 %q 不存在：%+v", name, s.Snapshot().Globals)
	return ""
}

func runToFinish(t *testing.T, src string) *Session {
	t.Helper()
	s, err := NewSession(src)
	if err != nil {
		t.Fatalf("NewSession 解析失败: %v", err)
	}
	s.Step(string(StepContinue))
	return s
}

func TestArithmeticInt64AndOverflow(t *testing.T) {
	s := runToFinish(t, "let x = 7 / 2;\nlet y = -7 % 2;\nlet m = 6 * 7;\n")
	if got := globalVal(t, s, "x"); got != "3" {
		t.Fatalf("整数除法向零截断：x=%s，期望 3", got)
	}
	if got := globalVal(t, s, "y"); got != "-1" {
		t.Fatalf("Go 语义取模（余数随被除数）：y=%s，期望 -1", got)
	}
	if got := globalVal(t, s, "m"); got != "42" {
		t.Fatalf("乘法：m=%s，期望 42", got)
	}

	// int64 上溢必须报错，而不是静默回绕。
	s2, err := NewSession("let z = 9223372036854775807 + 1;\n")
	if err != nil {
		t.Fatalf("字面量在范围内应可解析: %v", err)
	}
	s2.Step(string(StepContinue))
	if s2.State != "error" || !strings.Contains(s2.Err.Msg, "溢出") {
		t.Fatalf("上溢应产生溢出错误，state=%s err=%v", s2.State, s2.Err)
	}

	// 除零。
	s3 := runToFinish(t, "let z = 1 / 0;\n")
	if s3.State != "error" || !strings.Contains(s3.Err.Msg, "除以零") {
		t.Fatalf("除零应报错，state=%s err=%v", s3.State, s3.Err)
	}

	// 超 int64 的字面量在解析期拒绝。
	if _, err := NewSession("let z = 99999999999999999999999;\n"); err == nil ||
		!strings.Contains(err.Error(), "64 位") {
		t.Fatalf("超范围字面量应报 int64 错误，got err=%v", err)
	}
}

func TestPrintOutput(t *testing.T) {
	s := runToFinish(t, "print(1, 2 + 3);\nprint(true);\n")
	want := []string{"1 5", "true"}
	if len(s.Output) != len(want) {
		t.Fatalf("print 输出行数=%d，期望 %d：%v", len(s.Output), len(want), s.Output)
	}
	for i := range want {
		if s.Output[i] != want[i] {
			t.Fatalf("输出[%d]=%q，期望 %q", i, s.Output[i], want[i])
		}
	}
}

func TestFactorialAndSteppingModes(t *testing.T) {
	src := "fn add(a, b) {\n  return a + b;\n}\n\nlet x = add(2, 3);\nlet y = x + 1;\n"
	s, err := NewSession(src)
	if err != nil {
		t.Fatal(err)
	}
	// 载入后停在主程序第一条语句（第 5 行 let x）。
	if s.Pause.Reason != PauseStart || s.Mach.top().Cur.Line != 5 {
		t.Fatalf("初始暂停位置错误：%+v", s.Pause)
	}
	// 步过：调用整体执行，停在下一条主语句（第 6 行 let y）。
	s.Step(string(StepOver))
	if s.State != "paused" || s.Mach.top().Cur.Line != 6 || s.Mach.top().DisplayName != "main" {
		t.Fatalf("步过应停在主程序第 6 行，state=%s top=%+v", s.State, s.Mach.top())
	}
	s.Step(string(StepContinue))
	if s.State != "finished" {
		t.Fatalf("继续后应结束，state=%s err=%v", s.State, s.Err)
	}
	if got := globalVal(t, s, "y"); got != "6" {
		t.Fatalf("y=%s，期望 6（x=5）", got)
	}

	// 步入：从首条主语句直接进入 add 的 return。
	s2, _ := NewSession(src)
	s2.Step(string(StepInto))
	top := s2.Mach.top()
	if top.DisplayName != "add" || top.Version.ID != "add#v1" || top.Cur.Line != 2 {
		t.Fatalf("步入应停在 add@add#v1 第2行，got %s@%s L%d", top.DisplayName, top.Version.ID, top.Cur.Line)
	}
	// 步出：add 返回后停在调用者的下一个语句边界（主程序第 6 行）。
	s2.Step(string(StepOut))
	top = s2.Mach.top()
	if top.DisplayName != "main" || top.Cur.Line != 6 {
		t.Fatalf("步出应停在主程序第 6 行，got %s L%d", top.DisplayName, top.Cur.Line)
	}
}

func TestBreakpointAmbiguousMappingSuspends(t *testing.T) {
	oldSrc := "fn f(n) {\n  return 0;\n  if (n) {\n    return 1;\n  }\n}\n"
	s, err := NewSession(oldSrc)
	if err != nil {
		t.Fatal(err)
	}
	// 断点绑在顶层 return 0（切片第 2 行，key=body[0]）。
	bp, err := s.AddBreakpoint("bp-amb", "f", "", 2)
	if err != nil {
		t.Fatal(err)
	}
	if bp.Key != "body[0]" || bp.Status != BPSActive {
		t.Fatalf("断点绑定异常：%+v", bp)
	}
	newSrc := "fn f(n) {\n  if (n) {\n    return 0;\n  }\n  if (n > 1) {\n    return 0;\n  }\n}\n"
	rep := s.ReplaceFunction("f", newSrc)
	if !rep.OK {
		t.Fatalf("替换应成功: %s", rep.Error)
	}
	if bp.Status != BPSuspended || !strings.Contains(bp.SuspendReason, "2 条") {
		t.Fatalf("两个同结构候选时应悬置并说明歧义，status=%s reason=%s", bp.Status, bp.SuspendReason)
	}
	// 悬置断点不得命中：继续执行不会停在它上面（程序会因 n 未定义……改用无运行错误的程序）。
	// 用户确认：在新版本第 3 行（第一个 return 0）重新绑定。
	rebound, err := s.RebindBreakpoint("bp-amb", "f", "", 3)
	if err != nil {
		t.Fatal(err)
	}
	if rebound.Status != BPSActive || rebound.VersionID != "f#v2" || rebound.Line != 3 {
		t.Fatalf("重绑异常：%+v", rebound)
	}
}

func TestSyntaxErrorRejectionDoesNotAffectLiveProgram(t *testing.T) {
	src := "fn f(n) {\n  if (n <= 1) {\n    return 1;\n  }\n  return n * f(n - 1);\n}\n\nlet a = f(3);\n"
	s, err := NewSession(src)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := s.AddBreakpoint("bp-rec", "f", "", 5); err != nil {
		t.Fatal(err)
	}
	s.Step(string(StepContinue)) // 停在 f(3) 的递归语句
	if s.State != "paused" || s.Mach.top().Version.ID != "f#v1" {
		t.Fatalf("预期停在 f@v1，state=%s", s.State)
	}
	liveFrames := len(s.Mach.Frames)

	rep := s.ReplaceFunction("f", "fn f(n {\n  return n + 2;\n}")
	if rep.OK {
		t.Fatal("语法错误的替换必须被拒绝")
	}
	if len(s.Versions["f"]) != 1 || s.CurrentVersion("f").Ordinal != 1 {
		t.Fatal("拒绝后版本链必须保持 v1")
	}
	if len(s.Mach.Frames) != liveFrames {
		t.Fatal("失败替换不得改动活动栈帧")
	}
	s.Step(string(StepContinue)) // 命中 f(2) 的旧断点
	if got := formatValue(s.Mach.top().Args[0]); got != "2" {
		t.Fatalf("旧程序应继续递归到 n=2，got %s", got)
	}
	s.Step(string(StepContinue)) // 跑完 a=6
	if s.State != "finished" || globalVal(t, s, "a") != "6" {
		t.Fatalf("旧程序应正常结束且 a=6，state=%s a=%s", s.State, func() string {
			v, _ := s.GlobalEnv.Get("a")
			return formatValue(v)
		}())
	}
}

func TestShippedExamplesReplayExpectations(t *testing.T) {
	cases := []struct {
		file  string
		check func(*testing.T, *Report)
	}{
		{"../../web/examples/recursion-replace.actions.json", func(t *testing.T, r *Report) {
			if !r.OK || len(r.Trace) != 13 {
				t.Fatalf("递归脚本轨迹长度异常 ok=%v n=%d", r.OK, len(r.Trace))
			}
			if got := globalValFromSnapshot(r.Final, "answer"); got != "2424" {
				t.Fatalf("answer=%s，期望 2424", got)
			}
			replaceEntry := r.Trace[8] // seq 9
			if !replaceEntry.Result.Replace.OK {
				t.Fatal("替换应成功")
			}
			var mapped, suspended []string
			for _, m := range replaceEntry.Result.Replace.Mappings {
				if m.Status == "active" {
					mapped = append(mapped, m.BPID)
				}
				if m.Status == "suspended" {
					suspended = append(suspended, m.BPID)
				}
			}
			if strings.Join(mapped, ",") != "bp-base" || strings.Join(suspended, ",") != "bp-rec" {
				t.Fatalf("映射结果错误 mapped=%v suspended=%v", mapped, suspended)
			}
		}},
		{"../../web/examples/closure.actions.json", func(t *testing.T, r *Report) {
			if got := globalValFromSnapshot(r.Final, "r"); got != "7" {
				t.Fatalf("r=%s 期望 7", got)
			}
			if got := globalValFromSnapshot(r.Final, "r2"); got != "114" {
				t.Fatalf("r2=%s 期望 114", got)
			}
			into := r.Trace[4].Snapshot.Stack[0] // seq 5
			if into.VersionID != "make#v1" || into.DisplayName != "add" {
				t.Fatalf("旧闭包帧版本错误：%s %s", into.DisplayName, into.VersionID)
			}
			var x string
			for _, v := range into.Captured {
				if v.Name == "x" {
					x = v.Value
				}
			}
			if x != "5" {
				t.Fatalf("捕获 x=%s 期望 5", x)
			}
		}},
	}
	for _, tc := range cases {
		raw, err := os.ReadFile(tc.file)
		if err != nil {
			t.Fatalf("读取 %s: %v", tc.file, err)
		}
		var log ActionLog
		if err := json.Unmarshal(raw, &log); err != nil {
			t.Fatalf("解析 %s: %v", tc.file, err)
		}
		rep := Replay(log.Actions)
		tc.check(t, rep)
	}
}

func globalValFromSnapshot(snap *SnapshotDTO, name string) string {
	for _, g := range snap.Globals {
		if g.Name == name {
			return g.Value
		}
	}
	return "<missing>"
}

func TestHTTPHandlersWithRecorder(t *testing.T) {
	initial, err := web.FS.ReadFile("examples/recursion-replace.mini")
	if err != nil {
		t.Fatal(err)
	}
	srv, err := NewServer(web.FS, string(initial))
	if err != nil {
		t.Fatal(err)
	}
	h := srv.Handler()

	// GET /api/state
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "/api/state", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "fact#v1") {
		t.Fatalf("/api/state 响应异常 code=%d body=%s", rec.Code, rec.Body.String()[:min(200, len(rec.Body.String()))])
	}

	// 先在 fact 递归语句（切片第 5 行）设断点，再继续。
	rec = httptest.NewRecorder()
	body := strings.NewReader(`{"type":"addBreakpoint","id":"bp-http","fnName":"fact","line":5}`)
	req = httptest.NewRequest(http.MethodPost, "/api/actions", body)
	req.Header.Set("Content-Type", "application/json")
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "bp-http") {
		t.Fatalf("/api/actions addBreakpoint 异常 code=%d body=%s", rec.Code, rec.Body.String()[:300])
	}

	rec = httptest.NewRecorder()
	body = strings.NewReader(`{"type":"step","mode":"continue"}`)
	req = httptest.NewRequest(http.MethodPost, "/api/actions", body)
	req.Header.Set("Content-Type", "application/json")
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "bp-http") {
		t.Fatalf("/api/actions step 异常 code=%d body=%s", rec.Code, rec.Body.String()[:300])
	}

	// 静态首页。
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "DebugLab") {
		t.Fatalf("首页静态服务异常 code=%d", rec.Code)
	}

	// /api/examples 列表。
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/api/examples", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "recursion-replace.actions.json") {
		t.Fatalf("/api/examples 异常 code=%d body=%s", rec.Code, rec.Body.String()[:300])
	}

	// 内置动作日志作为静态资源可直接被浏览器 fetch。
	rec = httptest.NewRecorder()
	req = httptest.NewRequest(http.MethodGet, "/examples/recursion-replace.actions.json", nil)
	h.ServeHTTP(rec, req)
	if rec.Code != 200 || !strings.Contains(rec.Body.String(), "递归帧未退出时替换函数") {
		t.Fatalf("内置动作日志静态服务异常 code=%d", rec.Code)
	}
}

func TestLocateFunction(t *testing.T) {
	src, err := os.ReadFile(filepath.Join("..", "..", "web", "examples", "recursion-replace.mini"))
	if err != nil {
		t.Fatal(err)
	}
	r, err := LocateFunctionAt(string(src), 8) // 第 8 行是递归 return（整份源码坐标）
	if err != nil {
		t.Fatal(err)
	}
	if r.Name != "fact" || !strings.Contains(r.Source, "n * fact(n - 1)") {
		t.Fatalf("定位错误：%+v", r)
	}
}

func min(a, b int) int {
	if a < b {
		return a
	}
	return b
}
