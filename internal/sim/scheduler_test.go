package sim

import (
	"testing"
)

func TestSchedulerRejectsPastEvent(t *testing.T) {
	s := newScheduler()
	s.now = 10
	if _, err := s.scheduleAuto(Event{Time: 5, Kind: KindProbe, Label: "past"}, 10); err == nil {
		t.Fatal("scheduling before the current clock should be rejected")
	}
	if _, err := s.scheduleAuto(Event{Time: 10, Kind: KindProbe, Label: "now"}, 10); err != nil {
		t.Fatalf("an event exactly at the current clock should be allowed: %v", err)
	}
	if q := s.Queue(); len(q) != 1 || q[0].Label != "now" {
		t.Fatalf("queue = %+v", q)
	}
}

func TestSchedulerSeqIsMonotonicAcrossSameTime(t *testing.T) {
	s := newScheduler()
	var seqs []int64
	for i := 0; i < 5; i++ {
		ev, err := s.scheduleAuto(Event{Time: 0, Kind: KindProbe, Label: "e"}, 0)
		if err != nil {
			t.Fatal(err)
		}
		seqs = append(seqs, ev.Seq)
	}
	for i := 1; i < len(seqs); i++ {
		if seqs[i] <= seqs[i-1] {
			t.Fatalf("seq not monotonic: %v", seqs)
		}
	}
}

func TestRemoveWhereOnlyOwnedEvents(t *testing.T) {
	s := newScheduler()
	owned := true
	unowned := false
	s.scheduleAuto(Event{Time: 5, Kind: KindChunk, RequestID: "r1", Owned: owned}, 0)
	s.scheduleAuto(Event{Time: 6, Kind: KindComplete, RequestID: "r1", Owned: unowned}, 0)
	s.scheduleAuto(Event{Time: 7, Kind: KindChunk, RequestID: "r2", Owned: owned}, 0)
	removed := s.removeWhere(func(ev Event) bool { return ev.Owned && ev.RequestID == "r1" })
	if removed != 1 {
		t.Fatalf("removed = %d", removed)
	}
	q := s.Queue()
	if len(q) != 2 || q[0].RequestID != "r1" || q[0].Kind != KindComplete || q[1].RequestID != "r2" {
		t.Fatalf("queue after removal = %+v", q)
	}
}
