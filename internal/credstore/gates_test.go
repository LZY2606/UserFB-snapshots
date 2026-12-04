package credstore

import (
	"sync"
	"testing"
	"time"
)

func TestGateHoldReleaseReArmCycle(t *testing.T) {
	gs := NewGates()
	s, _ := testStore(t)
	s.gates = gs
	iss := mustIssue(t, s, "read", "doc-1")

	// First cycle: one request blocks, gets released, count returns to zero.
	gs.Hold(GateReserve)
	done := make(chan *APIError, 1)
	go func() {
		_, e := s.Reserve(iss.Token, "read", "doc-1", "req-1")
		done <- e
	}()
	waitBlocked(t, s, GateReserve, 1)
	if held, blocked := gs.Status(GateReserve); !held || blocked != 1 {
		t.Fatalf("want held/blocked=1, got %v/%d", held, blocked)
	}
	gs.Release(GateReserve)
	if e := <-done; e != nil {
		t.Fatalf("released reserve failed: %v", e)
	}
	deadline := time.Now().Add(time.Second)
	for time.Now().Before(deadline) {
		if _, blocked := gs.Status(GateReserve); blocked == 0 {
			break
		}
		time.Sleep(time.Millisecond)
	}
	if _, blocked := gs.Status(GateReserve); blocked != 0 {
		t.Fatalf("blocked count must return to zero after release, got %d", blocked)
	}

	// Second cycle on the same gate must block again (fresh channel). Use a
	// fresh credential so both requests start from the active state.
	iss2 := mustIssue(t, s, "read", "doc-2")
	gs.Hold(GateReserve)
	var wg sync.WaitGroup
	errs := make([]*APIError, 2)
	for i, req := range []string{"req-2", "req-3"} {
		wg.Add(1)
		go func(idx int, requestID string) {
			defer wg.Done()
			_, errs[idx] = s.Reserve(iss2.Token, "read", "doc-2", requestID)
		}(i, req)
	}
	waitBlocked(t, s, GateReserve, 2)
	gs.Release(GateReserve)
	wg.Wait()
	ok, conflict := 0, 0
	for _, e := range errs {
		if e == nil {
			ok++
		} else if e.Code == CodeReservationConflict {
			conflict++
		} else {
			t.Fatalf("unexpected error after re-armed gate: %v", e)
		}
	}
	if ok != 1 || conflict != 1 {
		t.Fatalf("re-armed gate: want 1 ok/1 conflict, got %d/%d", ok, conflict)
	}
}

func TestGateTimeoutDoesNotChangeState(t *testing.T) {
	store, _ := NewControlled(time.Minute, 20*time.Millisecond,
		time.Date(2026, 12, 5, 9, 0, 0, 0, time.UTC))
	iss := mustIssue(t, store, "read", "doc-1")
	store.HoldGate(GateReserve)
	_, e := store.Reserve(iss.Token, "read", "doc-1", "req-1")
	if e == nil || e.Code != CodeGateTimeout {
		t.Fatalf("want gate timeout, got %v", e)
	}
	store.ReleaseGate(GateReserve)
	// The timed-out request made no state transition; the credential is still
	// active and can be reserved normally.
	view, e := store.Reserve(iss.Token, "read", "doc-1", "req-1")
	if e != nil || view.Status != StatusReserved {
		t.Fatalf("reservation after gate timeout: view=%+v err=%v", view, e)
	}
}
