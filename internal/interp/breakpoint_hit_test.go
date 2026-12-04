package interp

import (
	"strings"
	"testing"
)

// TestMigratedBreakpointHitsNewVersion 验证自动迁移到新版本的断点
// 在后续运行中真的命中新版本帧；悬置断点则不会命中。
func TestMigratedBreakpointHitsNewVersion(t *testing.T) {
	src := "fn f(a) {\n  let x = a + 1;\n  return x;\n}\nprint(f(1));\nprint(f(2));\n"
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	f1 := vm.Cat.Current("f")
	info := f1.PathIndex["1"] // return 语句
	bp, err := vm.SetBreakpoint(f1.ID, info.ID)
	if err != nil {
		t.Fatal(err)
	}
	if err := vm.Step(StepInto); err != nil {
		t.Fatal(err)
	}
	// 同构替换：断点自动迁移到 f@2 的对应语句。
	sameShape := "fn f(a) {\n  let x = a + 2;\n  return x + 10;\n}\n"
	report, err := vm.ApplyReplacement("f", sameShape)
	if err != nil {
		t.Fatal(err)
	}
	if len(report.Migrated) != 1 {
		t.Fatalf("应自动迁移 1 个断点，实际 %+v", report)
	}
	f2 := vm.Cat.Current("f")
	if bp.CompID != f2.ID || bp.State != "active" {
		t.Fatalf("迁移后断点应绑定 f@2 且 active，实际 %+v", bp)
	}
	// 继续运行，应在 f@2 帧内命中断点。
	hit := false
	for i := 0; i < 30 && vm.Status() == StatusPaused; i++ {
		if err := vm.Step(StepRun); err != nil {
			t.Fatal(err)
		}
		if strings.HasPrefix(vm.Snapshot().PauseWhy, "breakpoint") {
			top := vm.top()
			if top.Comp != nil && top.Comp.ID == f2.ID && top.LastStmt == bp.Stmt {
				hit = true
				break
			}
		}
	}
	if !hit {
		t.Fatal("迁移后的断点应在 f@2 帧命中")
	}

	// 悬置断点不会命中：结构变化替换后直接跑到结束。
	src2 := "fn f(a) {\n  let x = a + 1;\n  return x;\n}\nprint(f(1));\n"
	vm2, err := NewVM(src2)
	if err != nil {
		t.Fatal(err)
	}
	g1 := vm2.Cat.Current("f")
	gInfo := g1.PathIndex["1"]
	bp2, _ := vm2.SetBreakpoint(g1.ID, gInfo.ID)
	vm2.Step(StepInto)
	vm2.ApplyReplacement("f", "fn f(a) {\n  return a + 2;\n}\n")
	if bp2.State != "suspended" {
		t.Fatal("结构变化后断点应悬置")
	}
	for vm2.Status() == StatusPaused {
		if err := vm2.Step(StepRun); err != nil {
			t.Fatal(err)
		}
		if strings.HasPrefix(vm2.Snapshot().PauseWhy, "breakpoint") {
			t.Fatal("悬置断点不应命中")
		}
	}
	if vm2.Status() != StatusTerminated {
		t.Fatalf("应正常结束，实际 %s", vm2.Status())
	}
}
