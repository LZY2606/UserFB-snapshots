package sim

import (
	"testing"
)

func mustSession(t *testing.T, script Script) *Session {
	t.Helper()
	s, err := NewSession(script)
	if err != nil {
		t.Fatal(err)
	}
	return s
}

func TestQueueOrderAtSameTime(t *testing.T) {
	s := newScheduler()
	if err := s.LoadProbeQueue([]ProbeEntry{
		{Time: 10, Seq: 1, Label: "A"},
		{Time: 10, Seq: 2, Label: "B"},
	}); err != nil {
		t.Fatal(err)
	}
	// An event created while A runs is numbered after everything already
	// queued, so it must run after B at the same virtual time.
	if _, err := s.scheduleAuto(Event{Time: 10, Kind: KindProbe, Label: "C"}, 0); err != nil {
		t.Fatal(err)
	}
	order := labels(s.Queue())
	if order != "A,B,C" {
		t.Fatalf("order = %s, want A,B,C", order)
	}
}

func TestAdvanceOnlyRunsDueEvents(t *testing.T) {
	script := Script{Start: plan("r1",
		ScriptEvent{Time: 10, Action: "headers"},
		ScriptEvent{Time: 20, Action: "chunk", Data: "hello "},
		ScriptEvent{Time: 30, Action: "chunk", Data: "world"},
		ScriptEvent{Time: 40, Action: "complete"},
	)}
	s := mustSession(t, script)
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(25); err != nil {
		t.Fatal(err)
	}
	snap := s.Snapshot()
	if snap.Received != "hello " {
		t.Fatalf("received = %q", snap.Received)
	}
	if snap.ConfirmedBytes != 6 {
		t.Fatalf("confirmed = %d", snap.ConfirmedBytes)
	}
	if snap.Pending != 2 {
		t.Fatalf("pending = %d", snap.Pending)
	}
}

func TestCancelRevokesRemainingButKeepsBytes(t *testing.T) {
	s := mustSession(t, Script{Start: plan("r1",
		ScriptEvent{Time: 10, Action: "chunk", Data: "ab"},
		ScriptEvent{Time: 20, Action: "chunk", Data: "cd"},
		ScriptEvent{Time: 30, Action: "complete"},
	)})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(10); err != nil {
		t.Fatal(err)
	}
	if err := s.Cancel("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(100); err != nil {
		t.Fatal(err)
	}
	snap := s.Snapshot()
	if snap.PageStatus != StatusCancelled {
		t.Fatalf("page = %s", snap.PageStatus)
	}
	if snap.Received != "ab" || snap.ConfirmedBytes != 2 {
		t.Fatalf("received=%q bytes=%d", snap.Received, snap.ConfirmedBytes)
	}
	if snap.Pending != 0 {
		t.Fatalf("pending = %d", snap.Pending)
	}
}

func TestStaleCompletionDoesNotMarkRetrySuccess(t *testing.T) {
	no := false
	s := mustSession(t, Script{
		Start: plan("r1",
			ScriptEvent{Time: 10, Action: "chunk", Data: "ab"},
			ScriptEvent{Time: 20, Action: "abort", Reason: "drop"},
			ScriptEvent{Time: 30, Action: "complete", Owned: &no},
		),
		Retry: plan("r2",
			ScriptEvent{Time: 0, Action: "chunk", Data: "ok"},
			ScriptEvent{Time: 10, Action: "complete"},
		),
	})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(20); err != nil {
		t.Fatal(err)
	}
	if err := s.Cancel("r1"); err != nil {
		t.Fatal(err)
	}
	if err := s.Retry("r2"); err != nil {
		t.Fatal(err)
	}
	// r1's unowned completion lands at its script time (30 ms absolute); r2
	// completes at 20 ms after the retry (20 ms absolute too). Ordering by seq
	// decides: r2's complete was created by the retry after r1's late event.
	if _, err := s.Advance(60); err != nil {
		t.Fatal(err)
	}
	snap := s.Snapshot()
	if snap.PageStatus != StatusCompleted {
		t.Fatalf("page = %s (retry should complete)", snap.PageStatus)
	}
	if snap.CurrentRequest != "r2" {
		t.Fatalf("current = %s", snap.CurrentRequest)
	}
	st := s.State()
	var r1 RequestState
	for _, r := range st.Requests {
		if r.ID == "r1" {
			r1 = r
		}
	}
	if r1.Status == ReqCompleted && r1.CompletedSeq != 0 {
		t.Fatalf("r1 should not have been notified as completed: %+v", r1)
	}
	if len(st.Stale) == 0 {
		t.Fatalf("expected a stale completion note")
	}
}

func TestCancelLosesRaceAgainstRetryActuallyRunsFirst(t *testing.T) {
	no := false
	s := mustSession(t, Script{
		Start: plan("r1",
			ScriptEvent{Time: 10, Action: "chunk", Data: "ab"},
			ScriptEvent{Time: 20, Action: "abort", Reason: "drop"},
			ScriptEvent{Time: 25, Action: "complete", Owned: &no},
		),
		Retry: plan("r2",
			ScriptEvent{Time: 0, Action: "chunk", Data: "ok"},
			ScriptEvent{Time: 20, Action: "complete"},
		),
	})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(20); err != nil {
		t.Fatal(err)
	}
	if err := s.Cancel("r1"); err != nil {
		t.Fatal(err)
	}
	if err := s.Retry("r2"); err != nil {
		t.Fatal(err)
	}
	// advance step-by-step so r1's late completion (absolute 25) fires before
	// r2's chunk at absolute 20 but before r2's complete at absolute 20+20.
	if _, err := s.Advance(25); err != nil {
		t.Fatal(err)
	}
	st := s.State()
	if st.Page != StatusLoading {
		t.Fatalf("page after late r1 completion = %s, want loading", st.Page)
	}
	if len(st.Stale) != 1 {
		t.Fatalf("stale = %+v", st.Stale)
	}
	if st.Stale[0].RequestID != "r1" {
		t.Fatalf("stale note is for %s", st.Stale[0].RequestID)
	}
	if _, err := s.Advance(40); err != nil {
		t.Fatal(err)
	}
	if s.Snapshot().PageStatus != StatusCompleted {
		t.Fatalf("r2 retry did not complete")
	}
}

func TestSessionsAreIndependent(t *testing.T) {
	e := NewEngine()
	mk := func() *Session {
		s, err := e.Create(Script{Start: plan("r1", ScriptEvent{Time: 10, Action: "complete"})})
		if err != nil {
			t.Fatal(err)
		}
		return s
	}
	a, b := mk(), mk()
	if err := a.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if err := b.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := a.Advance(10); err != nil {
		t.Fatal(err)
	}
	bState := b.State()
	if bState.Clock != 0 {
		t.Fatalf("session b clock advanced to %d", bState.Clock)
	}
	if bState.Page != StatusLoading {
		t.Fatalf("session b page = %s", bState.Page)
	}
	if a.State().Page != StatusCompleted {
		t.Fatalf("session a page = %s", a.State().Page)
	}
}

func TestProbeCreationRunsAfterQueuedSameTime(t *testing.T) {
	s := NewProbeSession()
	err := s.LoadProbeQueue([]ProbeEntry{
		{Time: 10, Seq: 1, Label: "A"},
		{Time: 10, Seq: 2, Label: "B"},
	}, map[string][]ProbeEntry{
		"A": {{Time: 10, Label: "C"}},
	})
	if err != nil {
		t.Fatal(err)
	}
	executed, err := s.RunProbes(10)
	if err != nil {
		t.Fatal(err)
	}
	if len(executed) != 3 || executed[0].Label != "A" || executed[1].Label != "B" || executed[2].Label != "C" {
		t.Fatalf("executed = %+v", executed)
	}
	if executed[2].Seq != 3 {
		t.Fatalf("C seq = %d, want 3", executed[2].Seq)
	}
}

func TestProbeRunsOnlyDueAndOrdersByTimeThenSeq(t *testing.T) {
	s := NewProbeSession()
	err := s.LoadProbeQueue([]ProbeEntry{
		{Time: 1, Seq: 1, Label: "early"},
		{Time: 5, Seq: 2, Label: "late"},
	}, nil)
	if err != nil {
		t.Fatal(err)
	}
	executed, err := s.RunProbes(3)
	if err != nil {
		t.Fatal(err)
	}
	if len(executed) != 1 || executed[0].Label != "early" {
		t.Fatalf("executed = %+v", executed)
	}
}

func TestReplayProducesIdenticalSequence(t *testing.T) {
	s := mustSession(t, MustDefaultScript())
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(40); err != nil {
		t.Fatal(err)
	}
	if err := s.Cancel("r1"); err != nil {
		t.Fatal(err)
	}
	if err := s.Retry("r2"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(80); err != nil {
		t.Fatal(err)
	}
	rep, err := s.Replay()
	if err != nil {
		t.Fatal(err)
	}
	if !rep.Identical {
		t.Fatalf("replay diverged: original %d snapshots, replayed %d", len(rep.Original), len(rep.Replayed))
	}
}

func TestPauseDoesNotAdvanceClock(t *testing.T) {
	s := mustSession(t, Script{Start: plan("r1", ScriptEvent{Time: 10, Action: "complete"})})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	s.Pause(true)
	if _, err := s.Advance(10); err == nil {
		t.Fatal("advance while paused should fail")
	}
	if s.State().Clock != 0 {
		t.Fatalf("clock advanced while paused: %d", s.State().Clock)
	}
	if s.State().Page != StatusLoading {
		t.Fatalf("page = %s", s.State().Page)
	}
	s.Pause(false)
	if _, err := s.Advance(10); err != nil {
		t.Fatal(err)
	}
	if s.State().Page != StatusCompleted {
		t.Fatalf("page = %s", s.State().Page)
	}
}

func labels(events []Event) string {
	out := ""
	for i, e := range events {
		if i > 0 {
			out += ","
		}
		out += e.Label
	}
	return out
}

func TestRetryRejectedWhileCompleted(t *testing.T) {
	s := mustSession(t, Script{Start: plan("r1", ScriptEvent{Time: 10, Action: "complete"})})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(10); err != nil {
		t.Fatal(err)
	}
	if err := s.Retry("r2"); err == nil {
		t.Fatal("retry of a completed download should be rejected")
	}
	if s.State().Clock != 10 || s.State().Page != StatusCompleted {
		t.Fatalf("rejected retry mutated the session: %+v", s.State())
	}
}

func TestStartRejectedWhileLoading(t *testing.T) {
	s := mustSession(t, Script{Start: plan("r1", ScriptEvent{Time: 10, Action: "complete"})})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if err := s.Start("r2"); err == nil {
		t.Fatal("second start should be rejected while loading")
	}
	if s.State().Page != StatusLoading || s.State().Current != "r1" {
		t.Fatalf("rejected start mutated state: %+v", s.State())
	}
}

func TestAbortLeavesLateEventsQueued(t *testing.T) {
	no := false
	s := mustSession(t, Script{Start: plan("r1",
		ScriptEvent{Time: 10, Action: "chunk", Data: "ab"},
		ScriptEvent{Time: 20, Action: "abort", Reason: "reset"},
		ScriptEvent{Time: 25, Action: "complete", Owned: &no},
	)})
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(20); err != nil {
		t.Fatal(err)
	}
	// The abort event is not a cancellation: the unowned late completion stays.
	if got := s.Snapshot().Pending; got != 1 {
		t.Fatalf("pending after abort = %d, want 1", got)
	}
	if _, err := s.Advance(25); err != nil {
		t.Fatal(err)
	}
	if len(s.State().Stale) != 1 {
		t.Fatalf("late completion after abort was not recorded as stale")
	}
	if s.Snapshot().PageStatus != StatusFailed {
		t.Fatalf("page changed to %s", s.Snapshot().PageStatus)
	}
}

func TestReplayKeepsPauseSwitch(t *testing.T) {
	s := mustSession(t, MustDefaultScript())
	if err := s.Start("r1"); err != nil {
		t.Fatal(err)
	}
	if _, err := s.Advance(20); err != nil {
		t.Fatal(err)
	}
	s.Pause(true)
	if _, err := s.Replay(); err != nil {
		t.Fatal(err)
	}
	if !s.State().Paused {
		t.Fatal("replay lost the pause switch")
	}
	if _, err := s.Advance(30); err == nil {
		t.Fatal("advance after replay should still be blocked while paused")
	}
}
