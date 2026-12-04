package interp

import "testing"

// TestStepModes 验证 into/over/out 的暂停边界。
func TestStepModes(t *testing.T) {
	src := `
fn g(x) {
  return x + 1;
}
fn f(a) {
  let b = g(a);
  return b;
}
print(f(10));
`
	// StepInto：每到一条语句边界就暂停，会进入被调用函数。
	vm, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	depths := map[int]bool{}
	steps := 0
	for vm.Status() == StatusPaused && steps < 30 {
		depths[len(vm.frames)] = true
		if err := vm.Step(StepInto); err != nil {
			t.Fatal(err)
		}
		steps++
	}
	if vm.Status() != StatusTerminated {
		t.Fatalf("into 单步应到达结束，实际 %s", vm.Status())
	}
	// 进入过 g（深度至少 3：主/f/g）。
	if !depths[3] {
		t.Fatalf("StepInto 应进入被调用函数 g，观测到的栈深集合 %v", depths)
	}

	// StepOver：在 f 中越过对 g 的调用时，不应进入比 f 更深的暂停帧。
	vm2, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	// 先单步进入 f：连续 into 直到出现 f 帧。
	for len(vm2.frames) < 2 {
		if err := vm2.Step(StepInto); err != nil {
			t.Fatal(err)
		}
	}
	fDepth := len(vm2.frames)
	maxDepth := fDepth
	for vm2.Status() == StatusPaused {
		if err := vm2.Step(StepOver); err != nil {
			t.Fatal(err)
		}
		if len(vm2.frames) > maxDepth {
			maxDepth = len(vm2.frames)
		}
		// 暂停点不应停在比 f 更深的帧里。
		if vm2.Status() == StatusPaused && len(vm2.frames) > fDepth {
			t.Fatal("StepOver 不应在被调用函数内部暂停")
		}
	}
	if vm2.Output()[0] != "11" {
		t.Fatalf("StepOver 跑完结果错误：%v", vm2.Output())
	}

	// StepOut：进入 g 后用 out，应在返回到 f 的下一条语句处暂停。
	vm3, err := NewVM(src)
	if err != nil {
		t.Fatal(err)
	}
	for {
		if err := vm3.Step(StepInto); err != nil {
			t.Fatal(err)
		}
		top := vm3.top()
		if top.Comp != nil && top.FnName == "g" {
			break
		}
		if vm3.Status() != StatusPaused {
			t.Fatal("未能单步进入 g")
		}
	}
	if err := vm3.Step(StepOut); err != nil {
		t.Fatal(err)
	}
	if vm3.Status() != StatusPaused {
		t.Fatalf("StepOut 后应在调用者中暂停，实际 %s", vm3.Status())
	}
	top := vm3.top()
	if top.Comp == nil || top.FnName != "f" {
		t.Fatalf("StepOut 应回到 f 帧，实际 label=%s", top.Label)
	}
}
