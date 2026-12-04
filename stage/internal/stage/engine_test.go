package stage

import (
	"strings"
	"testing"
)

func mustJoin(t *testing.T, e *Engine, op string) string {
	t.Helper()
	s, _, err := e.Join(op)
	if err != nil {
		t.Fatalf("join %s: %v", op, err)
	}
	return s.Token
}

func TestGoRequiresCurrentControllerStandby(t *testing.T) {
	e := NewEngine()
	ta := mustJoin(t, e, "A")
	if _, err := e.Standby(ta, "c1", 1); err != nil {
		t.Fatalf("standby: %v", err)
	}

	sb, _, err := e.Takeover("B")
	if err != nil {
		t.Fatalf("takeover: %v", err)
	}
	before := len(e.Snapshot().Receipts)

	// The old window's GO must be rejected, even though it still knows c1.
	if _, _, err := e.Go(ta, "c1"); err == nil || err.Code != "stale_session" {
		t.Fatalf("old go should be stale_session, got %v", err)
	}
	if got := len(e.Snapshot().Receipts); got != before {
		t.Fatalf("device received a request: %d -> %d", before, got)
	}
	// A fresh controller cannot go without re-arming.
	if _, _, err := e.Go(sb.Token, "c1"); err == nil || err.Code != "no_standby" {
		t.Fatalf("fresh controller go should need standby, got %v", err)
	}

	if _, err := e.Standby(sb.Token, "c1", 1); err != nil {
		t.Fatalf("re-standby: %v", err)
	}
	if _, r, err := e.Go(sb.Token, "c1"); err != nil {
		t.Fatalf("go after re-standby: %v", err)
	} else if r.Status != ReceiptConfirmed {
		t.Fatalf("expected confirmed, got %s", r.Status)
	}
}

func TestUnknownEffectIsNotResentByGo(t *testing.T) {
	e := NewEngine()
	tok := mustJoin(t, e, "A")
	if _, err := e.SetSimDevice(tok, ReplyLost); err != nil {
		t.Fatalf("sim: %v", err)
	}
	if _, err := e.Standby(tok, "c1", 1); err != nil {
		t.Fatalf("standby: %v", err)
	}
	_, r, err := e.Go(tok, "c1")
	if err != nil {
		t.Fatalf("go: %v", err)
	}
	if r.Status != ReceiptUnknown {
		t.Fatalf("want unknown, got %s", r.Status)
	}
	count := len(e.Snapshot().Receipts)

	if _, err := e.Standby(tok, "c1", 1); err != nil {
		t.Fatalf("standby again: %v", err)
	}
	if _, _, err := e.Go(tok, "c1"); err == nil || err.Code != "effect_unknown" {
		t.Fatalf("ordinary go should refuse unknown effect, got %v", err)
	}
	if got := len(e.Snapshot().Receipts); got != count {
		t.Fatalf("ordinary go created request: %d -> %d", count, got)
	}

	// Retry without a reason is refused.
	if _, _, err := e.Retry(tok, "c1", "  "); err == nil || err.Code != "invalid_reason" {
		t.Fatalf("empty reason should fail, got %v", err)
	}
	snap, retry, err := e.Retry(tok, "c1", "确认前一请求未到达设备")
	if err != nil {
		t.Fatalf("retry: %v", err)
	}
	if retry.RequestID == r.RequestID {
		t.Fatalf("retry reused request id %s", retry.RequestID)
	}
	if retry.PreviousRequestID != r.RequestID {
		t.Fatalf("retry previous id = %q, want %q", retry.PreviousRequestID, r.RequestID)
	}
	if len(snap.Receipts) != count+1 {
		t.Fatalf("retry should create exactly one new receipt")
	}
}

func TestEditCancelsStandby(t *testing.T) {
	e := NewEngine()
	tok := mustJoin(t, e, "A")
	if _, err := e.Standby(tok, "c1", 1); err != nil {
		t.Fatalf("standby: %v", err)
	}
	if e.Snapshot().Standby == nil {
		t.Fatal("expected standby")
	}
	title := "开场 · 观众席全暗"
	detail := "观众席顶灯全灭。"
	if _, err := e.Edit(tok, "c1", CuePatch{Title: &title, Detail: &detail}); err != nil {
		t.Fatalf("edit: %v", err)
	}
	s := e.Snapshot()
	if s.Standby != nil {
		t.Fatal("edit should cancel standby")
	}
	if s.Cues[0].Revision != 2 {
		t.Fatalf("revision = %d, want 2", s.Cues[0].Revision)
	}
	if _, _, err := e.Go(tok, "c1"); err == nil || err.Code != "no_standby" {
		t.Fatalf("go after edit should need re-standby, got %v", err)
	}
}

func TestRehearsalBackOnlyMovesPosition(t *testing.T) {
	e := NewEngine()
	tok := mustJoin(t, e, "A")
	if _, err := e.Standby(tok, "c1", 1); err != nil {
		t.Fatalf("standby: %v", err)
	}
	if _, _, err := e.Go(tok, "c1"); err != nil {
		t.Fatalf("go: %v", err)
	}
	if _, err := e.RehearsalForward(tok); err != nil {
		t.Fatalf("forward: %v", err)
	}
	if _, err := e.RehearsalForward(tok); err != nil {
		t.Fatalf("forward 2: %v", err)
	}
	before := len(e.Snapshot().Receipts)
	if _, err := e.RehearsalBack(tok); err != nil {
		t.Fatalf("back: %v", err)
	}
	s := e.Snapshot()
	if s.Position.Index != 1 || s.Position.CueID != "c2" {
		t.Fatalf("position = %+v, want index 1 / c2", s.Position)
	}
	if len(s.Receipts) != before {
		t.Fatal("rehearsal back must not add or remove receipts")
	}
	if s.Cues[0].LastReceipt == nil || s.Cues[0].LastReceipt.Status != ReceiptConfirmed {
		t.Fatal("executed effect must remain on the cue after rehearsal back")
	}
}

func TestStandbyRevisionMismatch(t *testing.T) {
	e := NewEngine()
	tok := mustJoin(t, e, "A")
	if _, err := e.Standby(tok, "c1", 99); err == nil || !strings.Contains(err.Code, "revision") {
		t.Fatalf("want revision conflict, got %v", err)
	}
}
