package sim

import (
	"errors"
	"sort"
)

// Kind identifies a scheduled virtual-network event.
type Kind string

const (
	KindHeaders  Kind = "headers"
	KindChunk    Kind = "chunk"
	KindAbort    Kind = "abort"
	KindComplete Kind = "complete"
	KindProbe    Kind = "probe" // generic scheduler probe used by the self-checks
)

// Event is one entry in a session's virtual scheduler queue. Events are
// ordered strictly by (Time, Seq); Seq is allocated monotonically per session.
type Event struct {
	Time      int64             `json:"time"`
	Seq       int64             `json:"seq"`
	Kind      Kind              `json:"kind"`
	RequestID string            `json:"requestId,omitempty"`
	Label     string            `json:"label,omitempty"`
	Data      string            `json:"data,omitempty"`
	Reason    string            `json:"reason,omitempty"`
	Headers   map[string]string `json:"headers,omitempty"`
	Owned     bool              `json:"owned"`
	Creates   []NewEvent        `json:"creates,omitempty"`
}

// NewEvent describes an event created by an already-running event. Time is the
// virtual millisecond at which it becomes due; Seq is assigned by the engine.
type NewEvent struct {
	Time      int64  `json:"time"`
	Kind      Kind   `json:"kind"`
	RequestID string `json:"requestId,omitempty"`
	Label     string `json:"label,omitempty"`
	Data      string `json:"data,omitempty"`
}

// Scheduler is a deterministic virtual-time priority queue. Calling AdvanceTo
// executes only events whose Time <= the requested clock. Events created while
// another event executes receive a larger Seq and therefore run after events
// that were already queued at the same virtual time.
type Scheduler struct {
	now     int64
	nextSeq int64
	queue   []Event
	popLog  []Event
}

func newScheduler() *Scheduler { return &Scheduler{nextSeq: 1} }

// Now returns the session's virtual clock.
func (s *Scheduler) Now() int64 { return s.now }

// Queue returns a copy of the pending queue in execution order.
func (s *Scheduler) Queue() []Event {
	out := make([]Event, len(s.queue))
	copy(out, s.queue)
	sortEvents(out)
	return out
}

func sortEvents(events []Event) {
	sort.SliceStable(events, func(i, j int) bool {
		if events[i].Time != events[j].Time {
			return events[i].Time < events[j].Time
		}
		return events[i].Seq < events[j].Seq
	})
}

// scheduleAuto assigns the next sequence number and inserts an event.
func (s *Scheduler) scheduleAuto(ev Event, atLeast int64) (Event, error) {
	if ev.Time < 0 {
		return Event{}, errors.New("event time must be a non-negative integer millisecond")
	}
	if atLeast < 0 {
		atLeast = 0
	}
	if ev.Time < atLeast {
		return Event{}, errors.New("cannot schedule an event in the past (event time is before the current virtual clock)")
	}
	ev.Seq = s.nextSeq
	s.nextSeq++
	s.queue = append(s.queue, ev)
	sortEvents(s.queue)
	return ev, nil
}

// LoadProbeQueue replaces the queue with explicit (time, seq, label) probes.
// The sequence numbers are validated and the engine's next Seq is moved past
// the largest supplied value so events created later always sort after them.
func (s *Scheduler) LoadProbeQueue(entries []ProbeEntry) error {
	seen := map[int64]bool{}
	for _, e := range entries {
		if e.Time < 0 || e.Seq < 0 {
			return errors.New("probe time and seq must be non-negative integers")
		}
		if seen[e.Seq] {
			return errors.New("probe seq values must be unique")
		}
		seen[e.Seq] = true
		s.queue = append(s.queue, Event{Time: e.Time, Seq: e.Seq, Kind: KindProbe, Label: e.Label})
		if e.Seq >= s.nextSeq {
			s.nextSeq = e.Seq + 1
		}
	}
	sortEvents(s.queue)
	return nil
}

// ProbeEntry is the script form used by the normal self-check: [time, seq, label].
type ProbeEntry struct {
	Time  int64
	Seq   int64
	Label string
}

func (s *Scheduler) removeWhere(pred func(Event) bool) int {
	kept := s.queue[:0]
	removed := 0
	for _, ev := range s.queue {
		if pred(ev) {
			removed++
			continue
		}
		kept = append(kept, ev)
	}
	s.queue = kept
	return removed
}

func (s *Scheduler) popEarliestDue(target int64) (Event, bool) {
	if len(s.queue) == 0 || s.queue[0].Time > target {
		return Event{}, false
	}
	ev := s.queue[0]
	s.queue = s.queue[1:]
	return ev, true
}
