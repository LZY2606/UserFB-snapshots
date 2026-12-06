package engine

import (
	"encoding/json"
	"testing"
)

func ptr(v int64) *int64 { return &v }

func TestSameTimeOrdersBySeqAndCreatedEventsGoLast(t *testing.T) {
	// Materials normal case: A(seq 1) and B(seq 2) at t=10, A creates C at t=10.
	specs := []EventSpec{
		{Time: 10, Seq: ptr(1), Kind: "chunk", Request: "r", Data: "A", Label: "A"},
		{Time: 10, Seq: ptr(2), Kind: "chunk", Request: "r", Data: "B", Label: "B"},
	}
	specs[0].Create = []EventSpec{{Time: 10, Seq: ptr(3), Kind: "chunk", Request: "r", Data: "C", Label: "C"}}
	got, err := SimulateQueue(specs, 10)
	if err != nil {
		t.Fatal(err)
	}
	labels := make([]string, len(got))
	for i, ev := range got {
		labels[i] = ev.Label
	}
	if len(labels) != 3 || labels[0] != "A" || labels[1] != "B" || labels[2] != "C" {
		t.Fatalf("want execution order A,B,C; got %v", labels)
	}
}

func TestCreatedEventSeqExceedsEveryQueuedSeq(t *testing.T) {
	s := NewSession("s")
	// Two hand-written events with explicit seqs; a later event at the same
	// time gets seq MaxSeq+1.
	if _, err := s.sched.Schedule(EventSpec{Time: 5, Kind: "chunk", Request: "x", Data: "a", Seq: ptr(7)}); err != nil {
		t.Fatal(err)
	}
	ev, err := s.sched.Schedule(EventSpec{Time: 5, Kind: "chunk", Request: "x", Data: "b"})
	if err != nil {
		t.Fatal(err)
	}
	if ev.Seq != 8 {
		t.Fatalf("new event seq = %d, want 8", ev.Seq)
	}
}

func TestAdvanceOnlyExecutesDueEvents(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 5, Kind: "headers", Request: "r1", Status: intPtr(200), Headers: json.RawMessage(`{"content-type":"text/plain"}`)},
		{Time: 15, Kind: "chunk", Request: "r1", Data: "late"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(10)}); err != nil {
		t.Fatal(err)
	}
	if s.clock != 10 {
		t.Fatalf("clock = %d, want 10", s.clock)
	}
	if len(s.sched.Pending()) != 1 || s.sched.Pending()[0].Time != 15 {
		t.Fatalf("pending should be the single t=15 chunk, got %+v", s.sched.Pending())
	}
	if s.pageView().ResponseStatus == 0 && len(s.pageView().Headers) == 0 {
		t.Fatal("the t=5 headers should have executed")
	}
	if s.pageView().Received != "" {
		t.Fatalf("t=15 chunk must not have executed, received=%q", s.pageView().Received)
	}
}

func TestCancelRevokesRemainingEventsButKeepsDeliveredBytes(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 1, Kind: "headers", Request: "r1", Status: intPtr(200)},
		{Time: 5, Kind: "chunk", Request: "r1", Data: "ab"},
		{Time: 9, Kind: "chunk", Request: "r1", Data: "cd"},
		{Time: 12, Kind: "complete", Request: "r1"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(5)}); err != nil {
		t.Fatal(err)
	}
	if s.pageView().Received != "ab" || s.pageView().ReceivedBytes != 2 {
		t.Fatalf("after t=5 want ab/2, got %q/%d", s.pageView().Received, s.pageView().ReceivedBytes)
	}
	if _, err := s.Apply(Action{Op: "cancel", Request: "r1"}); err != nil {
		t.Fatal(err)
	}
	if pending := s.sched.Pending(); len(pending) != 0 {
		t.Fatalf("cancel should remove all remaining events, got %d", len(pending))
	}
	if s.pageView().Received != "ab" || s.pageView().ReceivedBytes != 2 {
		t.Fatalf("cancel must not rewrite delivered bytes, got %q/%d", s.pageView().Received, s.pageView().ReceivedBytes)
	}
	rec, ok := s.requests["r1"]
	if !ok || rec.Status != StateCancelled {
		t.Fatalf("r1 status = %v, want cancelled", rec)
	}
}

func TestLateCompleteCannotMarkRetrySuccessful(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 1, Kind: "chunk", Request: "r1", Data: "ab"},
		{Time: 4, Kind: "disconnect", Request: "r1", Reason: "断开"},
		// Old completion arrives late and must not complete r2.
		{Time: 9, Kind: "complete", Request: "r1"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "retry", Request: "r2", Events: []EventSpec{
		{Time: 5, Kind: "chunk", Request: "r2", Data: "xy"},
		{Time: 12, Kind: "complete", Request: "r2"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(9)}); err != nil {
		t.Fatal(err)
	}
	if s.pageView().Status != StateLoading || s.pageView().RequestID != "r2" {
		t.Fatalf("page = %s/%s, want loading/r2", s.pageView().Status, s.pageView().RequestID)
	}
	if s.pageView().Received != "xy" || s.pageView().ReceivedBytes != 2 {
		t.Fatalf("page received = %q/%d, want xy/2", s.pageView().Received, s.pageView().ReceivedBytes)
	}
	if s.pageView().IgnoredLateCompletions != 1 {
		t.Fatalf("ignored late completions = %d, want 1", s.pageView().IgnoredLateCompletions)
	}
	// r1's late complete must be recorded as ignored, not applied.
	for _, ev := range s.executed {
		if ev.Kind == KindComplete && ev.Request == "r1" && ev.Applied {
			t.Fatalf("late complete for r1 was applied: %+v", ev)
		}
	}
}

func TestReplayReproducesIdenticalSnapshotSequence(t *testing.T) {
	s := NewSession("s")
	script := []Action{
		{Op: "retry", Request: "r1", Events: []EventSpec{
			{Time: 1, Kind: "headers", Request: "r1", Status: intPtr(200)},
			{Time: 5, Kind: "chunk", Request: "r1", Data: "ab"},
			{Time: 9, Kind: "disconnect", Request: "r1", Reason: "断开"},
		}},
		{Op: "advance", Time: ptr(6)},
		{Op: "retry", Request: "r2", Events: []EventSpec{
			{Time: 12, Kind: "chunk", Request: "r2", Data: "成功"},
			{Time: 20, Kind: "complete", Request: "r2"},
		}},
		{Op: "advance", Time: ptr(15)},
		{Op: "advance", Time: ptr(25)},
	}
	for _, a := range script {
		if _, err := s.Apply(a); err != nil {
			t.Fatal(err)
		}
	}
	before := snapshotKey(t, s)
	if _, err := s.Apply(Action{Op: "replay"}); err != nil {
		t.Fatal(err)
	}
	after := snapshotKey(t, s)
	if before != after {
		t.Fatalf("replay changed the state sequence\nbefore=%s\nafter =%s", before, after)
	}
	if s.clock != 25 {
		t.Fatalf("clock after replay = %d, want 25", s.clock)
	}
}

func TestPausedPanelDoesNotAdvanceClock(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 3, Kind: "chunk", Request: "r1", Data: "x"},
	}}); err != nil {
		t.Fatal(err)
	}
	// Pause, refresh and a bare state read must not move the clock or execute.
	for _, a := range []Action{{Op: "pause"}, {Op: "refresh"}, {Op: "state"}} {
		if _, err := s.Apply(a); err != nil {
			t.Fatal(err)
		}
	}
	if s.clock != 0 {
		t.Fatalf("clock = %d, want 0", s.clock)
	}
	if len(s.sched.Pending()) != 1 || len(s.executed) != 0 {
		t.Fatalf("pause/refresh must not execute events: pending=%d executed=%d", len(s.sched.Pending()), len(s.executed))
	}
}

func TestSessionsAreIsolatedClocks(t *testing.T) {
	r := NewRegistry()
	a, _ := r.Get("a")
	b, _ := r.Get("b")
	if _, err := a.Apply(Action{Op: "retry", Request: "r", Events: []EventSpec{{Time: 10, Kind: "chunk", Request: "r", Data: "x"}}}); err != nil {
		t.Fatal(err)
	}
	if _, err := b.Apply(Action{Op: "retry", Request: "r", Events: []EventSpec{{Time: 10, Kind: "chunk", Request: "r", Data: "y"}}}); err != nil {
		t.Fatal(err)
	}
	if _, err := a.Apply(Action{Op: "advance", Time: ptr(10)}); err != nil {
		t.Fatal(err)
	}
	if a.clock != 10 {
		t.Fatalf("a clock = %d, want 10", a.clock)
	}
	if b.clock != 0 {
		t.Fatalf("b clock = %d, want 0 (isolation broken)", b.clock)
	}
	if len(b.executed) != 0 {
		t.Fatalf("b executed %d events, want 0", len(b.executed))
	}
}

func TestChunkBytesAreUTF8ByteCounts(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 1, Kind: "chunk", Request: "r1", Data: "中文"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(1)}); err != nil {
		t.Fatal(err)
	}
	// 中文 is 6 UTF-8 bytes, exactly what was delivered.
	if s.pageView().ReceivedBytes != 6 {
		t.Fatalf("received bytes = %d, want 6", s.pageView().ReceivedBytes)
	}
}

func TestCreatedEventRunsAfterQueueInLiveSession(t *testing.T) {
	// A live session: both A and B are queued at t=10, A creates C at t=10
	// when it executes. The real execution log must read A, B, C in seq order,
	// and the created event's seq must exceed both queued seqs.
	s := NewSession("live")
	if _, err := s.Apply(Action{Op: "retry", Request: "r", Events: []EventSpec{
		{Time: 10, Kind: "chunk", Request: "r", Data: "A", Label: "A", Create: []EventSpec{
			{Time: 10, Kind: "chunk", Request: "r", Data: "C", Label: "C"},
		}},
		{Time: 10, Kind: "chunk", Request: "r", Data: "B", Label: "B"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(10)}); err != nil {
		t.Fatal(err)
	}
	if len(s.executed) != 3 {
		t.Fatalf("executed %d events, want 3", len(s.executed))
	}
	for i, want := range []string{"A", "B", "C"} {
		if s.executed[i].Label != want {
			t.Fatalf("executed[%d] = %q, want %q", i, s.executed[i].Label, want)
		}
	}
	if s.executed[2].Seq <= s.executed[1].Seq {
		t.Fatalf("created event seq %d must exceed queued seq %d", s.executed[2].Seq, s.executed[1].Seq)
	}
	// The page content records the execution order too.
	if s.pageView().Received != "ABC" {
		t.Fatalf("received = %q, want ABC", s.pageView().Received)
	}
	if s.pageView().ReceivedBytes != 3 {
		t.Fatalf("receivedBytes = %d, want 3", s.pageView().ReceivedBytes)
	}
}

func TestPageIsProjectionOfCurrentRequest(t *testing.T) {
	// r1 fails with "ab" delivered. Switching to r2 must not carry r1's bytes
	// onto the page, and cancelling r1 while r2 is current must leave the page
	// showing r2's state.
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 1, Kind: "chunk", Request: "r1", Data: "ab"},
		{Time: 2, Kind: "disconnect", Request: "r1"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(2)}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "retry", Request: "r2", Events: []EventSpec{
		{Time: 3, Kind: "chunk", Request: "r2", Data: "cd"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(3)}); err != nil {
		t.Fatal(err)
	}
	// Cancel the now-non-current r1; the page still belongs to r2.
	if _, err := s.Apply(Action{Op: "cancel", Request: "r1"}); err != nil {
		t.Fatal(err)
	}
	p := s.pageView()
	if p.RequestID != "r2" || p.Status != StateLoading {
		t.Fatalf("page = %s/%s, want loading/r2", p.Status, p.RequestID)
	}
	if p.Received != "cd" || p.ReceivedBytes != 2 {
		t.Fatalf("page received = %q/%d, want cd/2", p.Received, p.ReceivedBytes)
	}
	// r1's own record still carries its bytes and cancelled status.
	if r := s.requests["r1"]; r.Received != "ab" || r.Status != StateCancelled {
		t.Fatalf("r1 record = %q/%s, want ab/cancelled", r.Received, r.Status)
	}
}

func TestSnapshotCarriesProjectedPage(t *testing.T) {
	s := NewSession("s")
	if _, err := s.Apply(Action{Op: "retry", Request: "r1", Events: []EventSpec{
		{Time: 1, Kind: "chunk", Request: "r1", Data: "xy"},
	}}); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Apply(Action{Op: "advance", Time: ptr(1)}); err != nil {
		t.Fatal(err)
	}
	if len(s.snaps) != 1 || s.snaps[0].Page.Received != "xy" || s.snaps[0].Page.RequestID != "r1" {
		t.Fatalf("snapshot page = %+v, want r1/xy", s.snaps[0].Page)
	}
}

func TestInvalidBatchDoesNotPartiallyApply(t *testing.T) {
	s := NewSession("s")
	// Second event is invalid (negative time). Neither it nor the first may be
	// scheduled, and the request must not be half-created.
	if _, err := s.Apply(Action{Op: "retry", Request: "rx", Events: []EventSpec{
		{Time: 1, Kind: "chunk", Request: "rx", Data: "ok"},
		{Time: -1, Kind: "chunk", Request: "rx", Data: "bad"},
	}}); err == nil {
		t.Fatal("invalid batch should fail")
	}
	if _, exists := s.requests["rx"]; exists {
		t.Fatal("failed batch must not create the request")
	}
	if len(s.sched.Pending()) != 0 {
		t.Fatalf("failed batch must not schedule events, got %d", len(s.sched.Pending()))
	}
	if len(s.journal) != 0 {
		t.Fatalf("failed batch must not be journaled, got %d", len(s.journal))
	}
}

func intPtr(v int) *int { return &v }

func snapshotKey(t *testing.T, s *Session) string {
	t.Helper()
	raw := s.Marshal()
	var st struct {
		Snapshots []Snapshot `json:"snapshots"`
	}
	if err := json.Unmarshal(raw, &st); err != nil {
		t.Fatal(err)
	}
	b, err := json.Marshal(st.Snapshots)
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}
