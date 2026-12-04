package gesture

import (
	"encoding/json"
	"testing"

	"gesturelab/web"
)

func loadSeed(t *testing.T, name string) Script {
	t.Helper()
	raw, err := web.FS.ReadFile("scripts/" + name)
	if err != nil {
		t.Fatalf("读取内置脚本 %s: %v", name, err)
	}
	var sc Script
	if err := json.Unmarshal(raw, &sc); err != nil {
		t.Fatalf("解析 %s: %v", name, err)
	}
	return sc
}

func winnerStep(t *testing.T, tr Trace, winner string) *StepTrace {
	t.Helper()
	for i := range tr.Steps {
		if tr.Steps[i].Winner == winner {
			return &tr.Steps[i]
		}
	}
	t.Fatalf("轨迹中没有 winner=%s 的步骤（winners=%v）", winner, tr.Winners)
	return nil
}

// TestNormalTie 对应 materials/cases.json 的 normal：6/6 相等 -> 竖向优先。
func TestNormalTie(t *testing.T) {
	tr := Replay(loadSeed(t, "normal-tie.json"))
	if tr.Winner != "sidebar-scroll" {
		t.Fatalf("winner = %q, want sidebar-scroll; winners=%v", tr.Winner, tr.Winners)
	}
	if len(tr.Winners) != 1 || tr.Winners[0] != "sidebar-scroll" {
		t.Fatalf("winners = %v, want [sidebar-scroll]", tr.Winners)
	}
	if tr.CancelCount != 1 {
		t.Fatalf("cancelCount = %d, want 1", tr.CancelCount)
	}
	decide := winnerStep(t, tr, "sidebar-scroll")
	if len(decide.Cancels) != 1 || decide.Cancels[0].To != "card-drag" || decide.Cancels[0].Reason != "lost" {
		t.Fatalf("裁决步取消记录不符: %+v", decide.Cancels)
	}
	var scroll, drag *CandidateTrace
	for i := range decide.Candidates {
		switch decide.Candidates[i].ID {
		case "sidebar-scroll":
			scroll = &decide.Candidates[i]
		case "card-drag":
			drag = &decide.Candidates[i]
		}
	}
	if scroll == nil || drag == nil {
		t.Fatalf("候选缺失: %+v", decide.Candidates)
	}
	if scroll.Distance != 6 || drag.Distance != 6 || !scroll.Crossed || !drag.Crossed {
		t.Fatalf("候选距离/越阈不符: scroll=%+v drag=%+v", scroll, drag)
	}
}

// TestCounterexampleAfterWin 对应 counterexample：drag 胜出后第二触点被拒绝。
func TestCounterexampleAfterWin(t *testing.T) {
	tr := Replay(loadSeed(t, "counterexample-after-win.json"))
	if len(tr.Winners) != 1 || tr.Winners[0] != "card-drag" {
		t.Fatalf("winners = %v, want [card-drag]", tr.Winners)
	}
	if tr.CancelCount != 0 {
		t.Fatalf("胜出时无落败者，cancelCount = %d, want 0", tr.CancelCount)
	}
	var secondDown *StepTrace
	for i := range tr.Steps {
		if tr.Steps[i].Type == "pointerdown" && tr.Steps[i].PointerID == 2 {
			secondDown = &tr.Steps[i]
		}
	}
	if secondDown == nil {
		t.Fatal("缺少第二触点按下步骤")
	}
	if !secondDown.Rejected || secondDown.Note != "second-pointer-after-win" {
		t.Fatalf("第二触点未被拒绝: %+v", secondDown)
	}
	if secondDown.Winner != "card-drag" {
		t.Fatalf("第二触点步骤 winner = %q, want card-drag", secondDown.Winner)
	}
	for _, st := range tr.Steps {
		if st.Winner == "pinch-zoom" {
			t.Fatal("pinch 不应在胜出后抢到手势")
		}
	}
}

// TestRecoveryCancel 对应 recovery：阈值内移动后 pointercancel。
func TestRecoveryCancel(t *testing.T) {
	tr := Replay(loadSeed(t, "recovery-cancel.json"))
	if tr.Winner != "" || len(tr.Winners) != 0 {
		t.Fatalf("recovery 不应有胜者: winner=%q winners=%v", tr.Winner, tr.Winners)
	}
	if tr.CancelCount != 1 {
		t.Fatalf("cancelCount = %d, want 1", tr.CancelCount)
	}
	if tr.CaptureAcquired != 1 || tr.CaptureReleased != 1 {
		t.Fatalf("捕获计数 acquired=%d released=%d, want 1/1", tr.CaptureAcquired, tr.CaptureReleased)
	}
	var cancelStep *StepTrace
	for i := range tr.Steps {
		if tr.Steps[i].Type == "pointercancel" {
			cancelStep = &tr.Steps[i]
		}
	}
	if cancelStep == nil || !cancelStep.Aborted {
		t.Fatalf("缺少 pointercancel 中止步骤: %+v", cancelStep)
	}
	if len(cancelStep.Cancels) != 1 || cancelStep.Cancels[0].To != "card-drag" ||
		cancelStep.Cancels[0].Reason != "pointercancel" {
		t.Fatalf("取消记录不符: %+v", cancelStep.Cancels)
	}
	if len(cancelStep.CaptureReleased) != 1 || cancelStep.CaptureReleased[0] != 1 {
		t.Fatalf("释放捕获记录不符: %+v", cancelStep.CaptureReleased)
	}
}

// TestPinchBeforeWin 验证胜出前第二触点允许缩放。
func TestPinchBeforeWin(t *testing.T) {
	tr := Replay(loadSeed(t, "pinch-before-win.json"))
	if tr.Winner != "pinch-zoom" {
		t.Fatalf("winner = %q, want pinch-zoom", tr.Winner)
	}
	if tr.CancelCount != 1 || tr.Steps[3].Cancels[0].To != "card-drag" {
		t.Fatalf("pinch 获胜时 drag 应收到一次落败取消, cancelCount=%d", tr.CancelCount)
	}
}

// TestConfigSnapshotMidGesture 验证刷新配置不影响进行中会话（与 JS 快照语义一致）。
func TestConfigSnapshotMidGesture(t *testing.T) {
	cfg := DefaultConfig() // threshold=6
	e := NewEngine(&cfg)
	e.Dispatch(InputStep{Type: "pointerdown", PointerID: 1, X: 100, Y: 100, Zone: "sidebar-card"})
	m1 := e.Dispatch(InputStep{Type: "pointermove", PointerID: 1, X: 104, Y: 104, Zone: "sidebar-card"})
	if m1.Winner != "" {
		t.Fatalf("位移 4 不应触发，winner=%s", m1.Winner)
	}
	// 模拟刷新配置：阈值改成 1。
	newCfg := DefaultConfig()
	newCfg.Threshold = 1
	e.SetConfig(newCfg)
	m2 := e.Dispatch(InputStep{Type: "pointermove", PointerID: 1, X: 105, Y: 105, Zone: "sidebar-card"})
	if m2.Winner != "" {
		t.Fatalf("进行中会话应沿用快照阈值 6，位移 5 不应触发，winner=%s", m2.Winner)
	}
	m3 := e.Dispatch(InputStep{Type: "pointermove", PointerID: 1, X: 106, Y: 106, Zone: "sidebar-card"})
	if m3.Winner != "sidebar-scroll" {
		t.Fatalf("6/6 应按旧快照裁决竖向优先，winner=%s", m3.Winner)
	}
}
