package interp

import (
	"strings"
	"testing"
)

// runToEnd 反复单步直到结束，返回输出与可能的错误。
func runToEnd(t *testing.T, vm *VM) ([]string, error) {
	t.Helper()
	for vm.Status() == StatusPaused {
		if err := vm.Step(StepRun); err != nil {
			return vm.Output(), err
		}
	}
	return vm.Output(), nil
}

func TestBasicEvalAndPrint(t *testing.T) {
	src := `
let base = 40;
fn add(a, b) {
  return a + b;
}
print(add(base, 2));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "42" {
		t.Fatalf("期望输出 42，实际 %v", out)
	}
}

func TestRecursion(t *testing.T) {
	src := `
fn fact(n) {
  if (n <= 1) {
    return 1;
  }
  return n * fact(n - 1);
}
print(fact(5));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "120" {
		t.Fatalf("fact(5) 期望 120，实际 %v", out)
	}
}

func TestOverflowAndDivideByZero(t *testing.T) {
	cases := []string{
		"fn f() { return 9223372036854775807 + 1; }\nprint(f());\n",
		"fn f() { return 1 / 0; }\nprint(f());\n",
		// minInt64 无法用正数字面量直接写出，先构造它，再对其取负触发溢出。
		"fn f() { let m = 0 - 9223372036854775807 - 1; return -m; }\nprint(f());\n",
	}
	for _, src := range cases {
		vm, err := NewVM(src)
		if err != nil {
			t.Fatal(err)
		}
		_, err = runToEnd(t, vm)
		if err == nil {
			t.Fatalf("源码 %q 应当产生运行期错误", src)
		}
		if vm.Status() != StatusError {
			t.Fatalf("期望 error 状态，实际 %s", vm.Status())
		}
	}
}

func TestSyntaxErrorRejected(t *testing.T) {
	src := "fn f() { return 1; }\nprint(f());\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	// 单步进入 f，制造一个存活的 f 帧。
	if err := vm.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	before := vm.Snapshot()
	_, err = vm.ApplyReplacement("f", "fn f( { return 2; }")
	if err == nil {
		t.Fatal("语法错误的草稿必须被拒绝")
	}
	after := vm.Snapshot()
	if len(after.Frames) != len(before.Frames) {
		t.Fatal("被拒绝的替换不得改变栈")
	}
	// 旧程序仍可继续单步直到正常结束。
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "1" {
		t.Fatalf("拒绝后旧程序应继续输出 1，实际 %v", out)
	}
}

// TestHotSwapActiveFrame 覆盖“递归帧尚未退出时改函数”：
// 已经在栈上的旧帧继续跑 f@1，之后从全局名字发起的新调用进入 f@2。
func TestHotSwapActiveFrame(t *testing.T) {
	src := `
fn f(n) {
  if (n <= 0) {
    return 0;
  }
  return 1 + f(n - 1);
}
print(f(3));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	// 在递归 return 语句（结构路径 1）上设断点：命中时 f(3) 已在栈上，
	// 但它对 f(n-1) 的调用尚未发生。
	f1 := vm.Cat.Current("f")
	info := f1.PathIndex["1"]
	if info == nil {
		t.Fatal("f@1 应存在路径为 1 的递归 return 语句")
	}
	bp, err := vm.SetBreakpoint(f1.ID, info.ID)
	if err != nil {
		t.Fatal(err)
	}
	for vm.Status() == StatusPaused && !strings.HasPrefix(vm.Snapshot().PauseWhy, "breakpoint") {
		if err := vm.Step(StepRun); err != nil {
			t.Fatal(err)
		}
	}
	snap := vm.Snapshot()
	if len(snap.Frames) != 2 {
		t.Fatalf("首次命中断点时应有主帧和一个 f 帧，实际 %d 帧", len(snap.Frames))
	}
	// 此时递归尚未展开完成，替换函数。
	newSrc := "fn f(n) {\n  if (n <= 0) {\n    return 0;\n  }\n  return 100 + f(n - 1);\n}\n"
	report, err := vm.ApplyReplacement("f", newSrc)
	if err != nil {
		t.Fatal(err)
	}
	if report.NewCompID == report.OldCompID {
		t.Fatal("替换后应当产生新的版本 ID")
	}
	f2 := vm.Cat.Current("f")
	if f2.Label != "f@2" {
		t.Fatalf("新版本标签期望 f@2，实际 %s", f2.Label)
	}
	// 旧帧仍绑定 f@1。
	for _, fv := range vm.Snapshot().Frames {
		if fv.FnName == "f" && fv.CompID != f1.ID {
			t.Fatalf("存活帧必须保留旧版本 f@1，实际 compId=%d", fv.CompID)
		}
	}
	// 旧帧 f(3) 按 f@1 计算 1 + ...，但它发起的递归调用进入 f@2：
	// f@2(2)=100+f@2(1)=100+(100+0)=200，故 f(3)=1+200=201。
	vm.RemoveBreakpoint(bp.ID)
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "201" {
		t.Fatalf("新旧帧混合计算应输出 201，实际 %v", out)
	}
	// 栈快照中应同时出现 f@1 与 f@2 两种版本的帧（在结束前难以再观察，
	// 这里通过版本目录确认两个版本都存活）。
	if len(vm.Cat.Versions("f")) != 2 {
		t.Fatal("替换后旧版本 f@1 必须保留在目录中")
	}

	// 新会话验证：从全局名字发起的新调用进入 f@2。
	vm2, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	if err := vm2.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	if _, err := vm2.ApplyReplacement("f", newSrc); err != nil {
		t.Fatal(err)
	}
	out2, err := runToEnd(t, vm2)
	if err != nil {
		t.Fatal(err)
	}
	if len(out2) != 1 || out2[0] != "300" {
		t.Fatalf("新全局调用应按 f@2 输出 300，实际 %v", out2)
	}
}

// TestClosureKeepsOldVersionAndEnv 覆盖反例：早先创建的闭包保留
// 创建时引用的函数体与捕获环境，替换不影响它。
func TestClosureKeepsOldVersionAndEnv(t *testing.T) {
	src := `
fn make(x) {
  fn inner(y) {
    return x + y;
  }
  return inner(10);
}
print(make(1));
`
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	// inner 是嵌套函数，先确认它被编译成独立单元并能正确捕获 x。
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	if len(out) != 1 || out[0] != "11" {
		t.Fatalf("闭包捕获失败，期望 11，实际 %v", out)
	}

	// 顶层函数闭包场景：把函数值存入变量后替换全局名，旧闭包仍走旧版本。
	src2 := `
fn g(a) {
  return a + 1;
}
let kept = g;
fn caller(h) {
  return h(41);
}
print(caller(kept));
`
	vm2, err := NewVM(src2)
	if err != nil {
		t.Fatal(err)
	}
	// 第一次停在 let kept = g; 之前，再走一步把旧闭包值真正捕获进 kept。
	if err := vm2.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	if err := vm2.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	if _, err := vm2.ApplyReplacement("g", "fn g(a) {\n  return a + 999;\n}\n"); err != nil {
		t.Fatal(err)
	}
	out2, err := runToEnd(t, vm2)
	if err != nil {
		t.Fatal(err)
	}
	if len(out2) != 1 || out2[0] != "42" {
		t.Fatalf("旧闭包必须保留 g@1 输出 42，实际 %v", out2)
	}
}

func TestBreakpointMigrateAndSuspend(t *testing.T) {
	src := "fn f(a) {\n  let x = a + 1;\n  return x;\n}\nprint(f(1));\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	f1 := vm.Cat.Current("f")
	// 在 return 语句（结构路径 1）上设断点。
	info := f1.PathIndex["1"]
	if info == nil {
		t.Fatal("f@1 应存在路径为 1 的语句")
	}
	bp, err := vm.SetBreakpoint(f1.ID, info.ID)
	if err != nil {
		t.Fatal(err)
	}

	// 新版本：结构相同，路径 1 仍是 return —— 应自动迁移为 active。
	sameShape := "fn f(a) {\n  let x = a + 2;\n  return x + 10;\n}\n"
	if err := vm.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	report, err := vm.ApplyReplacement("f", sameShape)
	if err != nil {
		t.Fatal(err)
	}
	if len(report.Migrated) != 1 || len(report.Suspended) != 0 {
		t.Fatalf("同构替换应迁移断点，实际 migrated=%v suspended=%v", report.Migrated, report.Suspended)
	}
	if bp.State != "active" || bp.CompID != report.NewCompID {
		t.Fatalf("断点应在新版本上 active，实际 state=%s compId=%d", bp.State, bp.CompID)
	}

	// 再次替换为结构变化版本：删掉 let，路径 1 不再是同身份语句 → 悬置。
	changed := "fn f(a) {\n  return a + 2;\n}\n"
	report2, err := vm.ApplyReplacement("f", changed)
	if err != nil {
		t.Fatal(err)
	}
	if len(report2.Suspended) != 1 {
		t.Fatalf("结构变化后断点应悬置，实际 %+v", report2)
	}
	if bp.State != "suspended" {
		t.Fatalf("期望 suspended，实际 %s", bp.State)
	}
	if len(bp.Candidate) == 0 {
		t.Fatal("悬置断点应给出同行候选语句")
	}
	// 悬置断点不会命中。
	vm2, _ := NewVM(src)
	bp2, _ := vm2.SetBreakpoint(f1.ID, info.ID)
	vm2.Step(StepInto)
	vm2.ApplyReplacement("f", changed)
	if bp2.State != "suspended" {
		t.Fatal("复现场景中断点也应悬置")
	}
	// 用户确认映射到新版本唯一语句后重新激活。
	f3 := vm2.Cat.Current("f")
	target := f3.PathIndex["0"]
	if target == nil {
		t.Fatal("新版本路径 0 应存在语句")
	}
	if err := vm2.ConfirmBreakpoint(bp2.ID, target.ID); err != nil {
		t.Fatal(err)
	}
	if bp2.State != "active" || bp2.CompID != f3.ID {
		t.Fatalf("确认后断点应在 f@3 上 active，实际 %+v", bp2)
	}
}

func TestReplay(t *testing.T) {
	src := "fn f(a) {\n  return a + 1;\n}\nprint(f(1));\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	vm.Step(StepInto)
	vm.ApplyReplacement("f", "fn f(a) {\n  return a + 10;\n}\n")
	out, err := runToEnd(t, vm)
	if err != nil {
		t.Fatal(err)
	}
	script := vm.Script()
	if len(script.Actions) < 3 {
		t.Fatalf("动作记录过少：%+v", script.Actions)
	}
	replayed, err := Replay(script)
	if err != nil {
		t.Fatal(err)
	}
	out2, err := runToEnd(t, replayed)
	if err != nil {
		t.Fatal(err)
	}
	if strings.Join(out, "|") != strings.Join(out2, "|") {
		t.Fatalf("重放输出不一致：%v vs %v", out, out2)
	}
	if len(replayed.Actions()) != len(vm.Actions()) {
		t.Fatal("重放动作数量应一致")
	}
}

func TestFrameShowsOwnVersionSource(t *testing.T) {
	src := "fn f(a) {\n  return a + 1;\n}\nprint(f(1));\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	f1 := vm.Cat.Current("f")
	// 运行到 f 帧内部。
	vm.SetBreakpoint(f1.ID, firstStmtID(t, f1))
	for vm.Status() == StatusPaused && !strings.HasPrefix(vm.Snapshot().PauseWhy, "breakpoint") {
		vm.Step(StepRun)
	}
	newSrc := "fn f(a) {\n  return a + 100;\n}\n"
	vm.ApplyReplacement("f", newSrc)
	snap := vm.Snapshot()
	var fv *FrameView
	for i := range snap.Frames {
		if snap.Frames[i].FnName == "f" {
			fv = &snap.Frames[i]
		}
	}
	if fv == nil {
		t.Fatal("栈中应有 f 帧")
	}
	if fv.CompID != f1.ID {
		t.Fatal("旧帧必须显示旧版本 ID")
	}
	if !strings.Contains(strings.Join(fv.Lines, "\n"), "a + 1;") {
		t.Fatalf("旧帧源码必须是 f@1，实际 %v", fv.Lines)
	}
	if strings.Contains(strings.Join(fv.Lines, "\n"), "a + 100") {
		t.Fatal("旧帧不得显示新版本源码")
	}
}

func firstStmtID(t *testing.T, comp *Compilation) StmtID {
	t.Helper()
	info := comp.PathIndex["0"]
	if info == nil {
		t.Fatal("版本缺少路径 0 的语句")
	}
	return info.ID
}
