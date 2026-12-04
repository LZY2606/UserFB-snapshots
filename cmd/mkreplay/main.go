// mkreplay 构造一个“递归帧尚未退出时改函数”的调试会话，把全部调试动作
// 导出为可重放 JSON。输出可直接粘贴进界面的重放框，或用调试器 /api/replay 重演。
package main

import (
	"encoding/json"
	"fmt"
	"os"

	"hotswap-debugger/internal/interp"
)

const initial = `fn f(n) {
  if (n <= 0) {
    return 0;
  }
  return 1 + f(n - 1);
}
print(f(3));
`

const replacement = `fn f(n) {
  if (n <= 0) {
    return 0;
  }
  return 100 + f(n - 1);
}
`

func main() {
	vm, err := interp.NewVM(initial)
	if err != nil {
		panic(err)
	}
	f1 := vm.Cat.Current("f")
	info := f1.PathIndex["1"] // 递归 return 语句
	bp, err := vm.SetBreakpoint(f1.ID, info.ID)
	if err != nil {
		panic(err)
	}

	// 运行到递归 return 断点：此时 f(3) 帧存活，其递归调用尚未发生。
	for vm.Status() == interp.StatusPaused {
		if err := vm.Step(interp.StepRun); err != nil {
			panic(err)
		}
		if vm.Snapshot().PauseWhy != "" {
			break
		}
	}

	// 在语句边界发布替换，旧帧保留 f@1，之后新发起的调用进入 f@2。
	if _, err := vm.ApplyReplacement("f", replacement); err != nil {
		panic(err)
	}
	if err := vm.RemoveBreakpoint(bp.ID); err != nil {
		panic(err)
	}
	for vm.Status() != interp.StatusTerminated && vm.Status() != interp.StatusError {
		if err := vm.Step(interp.StepRun); err != nil {
			panic(err)
		}
	}

	script := vm.Script()
	raw, err := json.MarshalIndent(script, "", "  ")
	if err != nil {
		panic(err)
	}
	if _, err := os.Stdout.Write(raw); err != nil {
		panic(err)
	}
	fmt.Fprintln(os.Stderr, "动作数:", len(script.Actions), " 输出:", vm.Output())
}
