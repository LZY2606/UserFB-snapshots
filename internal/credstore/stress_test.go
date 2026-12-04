package credstore

import (
	"sync"
	"testing"
)

func TestStressConcurrentReservationsExactlyOneWins(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")

	const n = 50
	var wg sync.WaitGroup
	errs := make([]*APIError, n)
	for i := range n {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			_, errs[idx] = s.Reserve(iss.Token, "read", "doc-1", "req-"+itoa(idx))
		}(i)
	}
	wg.Wait()

	success, conflict := 0, 0
	for _, e := range errs {
		switch {
		case e == nil:
			success++
		case e.Code == CodeReservationConflict:
			conflict++
		default:
			t.Fatalf("unexpected error under contention: %v", e)
		}
	}
	if success != 1 || conflict != n-1 {
		t.Fatalf("want 1 success and %d conflicts, got %d and %d", n-1, success, conflict)
	}
}

func TestStressConcurrentSameRequestCommitsAreIdempotent(t *testing.T) {
	s, _ := testStore(t)
	iss := mustIssue(t, s, "read", "doc-1")
	if _, e := s.Reserve(iss.Token, "read", "doc-1", "req-1"); e != nil {
		t.Fatal(e)
	}

	const n = 30
	var wg sync.WaitGroup
	results := make([]*OperationResult, n)
	errs := make([]*APIError, n)
	for i := range n {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			results[idx], errs[idx] = s.Commit(iss.Token, "req-1")
		}(i)
	}
	wg.Wait()

	for i := range n {
		if errs[i] != nil {
			t.Fatalf("commit %d failed: %v", i, errs[i])
		}
		if results[i].EffectSeq != 1 {
			t.Fatalf("commit %d returned effectSeq=%d, want 1", i, results[i].EffectSeq)
		}
	}
	if s.Snapshot().Effects != 1 {
		t.Fatalf("concurrent same-request commits produced %d effects, want 1", s.Snapshot().Effects)
	}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var b [12]byte
	pos := len(b)
	for i > 0 {
		pos--
		b[pos] = byte('0' + i%10)
		i /= 10
	}
	return string(b[pos:])
}
