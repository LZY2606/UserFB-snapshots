package interp

import (
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// TestReplaySavedScript 读取随仓库保存的“递归中热替换”脚本并重放，
// 保证 docs/examples 里的动作文件是真实可重演的。
func TestReplaySavedScript(t *testing.T) {
	path := filepath.Join("..", "..", "docs", "examples", "replay-recursive.json")
	raw, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	var script ReplayScript
	if err := json.Unmarshal(raw, &script); err != nil {
		t.Fatal(err)
	}
	if script.Schema != 1 || len(script.Actions) == 0 {
		t.Fatalf("脚本格式异常：%+v", script)
	}
	vm, err := Replay(script)
	if err != nil {
		t.Fatal(err)
	}
	if vm.Status() != StatusTerminated {
		t.Fatalf("重放后应结束，实际状态 %s", vm.Status())
	}
	out := vm.Output()
	if len(out) != 1 || out[0] != "201" {
		t.Fatalf("重放保存脚本应输出 201，实际 %v", out)
	}
}
