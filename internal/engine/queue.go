// Package engine implements the deterministic virtual network used by the
// simulator. Everything here is virtual: no sockets, no timers and no real
// traffic. A session owns a clock and an event queue; time only moves when an
// explicit advance action is applied.
package engine

import (
	"encoding/json"
	"fmt"
	"sort"
	"strings"
)

// HeaderState is one response header in deterministic (name, value) order.
type HeaderState struct {
	Name  string `json:"name"`
	Value string `json:"value"`
}

// EventSpec is the wire form of a scheduled network event. Seq is optional;
// the scheduler always assigns a sequence number that is strictly larger than
// every sequence number already handed out in the same session.
type EventSpec struct {
	Time    int64           `json:"time"`
	Seq     *int64          `json:"seq,omitempty"`
	Kind    string          `json:"kind"`
	Request string          `json:"request,omitempty"`
	Data    string          `json:"data,omitempty"`
	Status  *int            `json:"status,omitempty"`
	Headers json.RawMessage `json:"headers,omitempty"`
	Reason  string          `json:"reason,omitempty"`
	// Label and Create are used by the pure scheduler simulator (see Simulate).
	Label  string      `json:"label,omitempty"`
	Create []EventSpec `json:"create,omitempty"`
}

// QueueEvent is a scheduled event with its assigned sequence number and
// normalized headers.
type QueueEvent struct {
	Time    int64         `json:"time"`
	Seq     int64         `json:"seq"`
	Kind    string        `json:"kind"`
	Request string        `json:"request,omitempty"`
	Data    string        `json:"data,omitempty"`
	Status  int           `json:"status,omitempty"`
	Headers []HeaderState `json:"headers,omitempty"`
	Reason  string        `json:"reason,omitempty"`
	Label   string        `json:"label,omitempty"`
	Create  []EventSpec   `json:"-"`
}

// Scheduler is an ordered queue of virtual events. Ordering is by
// (time, seq), both integers. New events receive a seq greater than every
// previously assigned seq, even at the same virtual time, which is what makes
// "event created while another event runs goes after everything already
// queued" hold.
type Scheduler struct {
	MaxSeq int64
	queue  []*QueueEvent
}

func NewScheduler() *Scheduler {
	return &Scheduler{MaxSeq: -1}
}

// Schedule validates and inserts an event. If the spec carries a seq that is
// not strictly larger than MaxSeq, it is replaced by MaxSeq+1. That keeps seq
// monotonic while accepting hand-written scripts.
func (s *Scheduler) Schedule(spec EventSpec) (*QueueEvent, error) {
	if err := validateSpec(spec); err != nil {
		return nil, err
	}
	seq := s.MaxSeq + 1
	if spec.Seq != nil && *spec.Seq > s.MaxSeq {
		// An explicit seq must be strictly larger than every seq already
		// assigned in this session, otherwise same-time ordering could go
		// backwards. A too-small value is bumped to MaxSeq+1.
		seq = *spec.Seq
	}
	status := 0
	if spec.Status != nil {
		status = *spec.Status
	}
	headers, err := parseHeaders(spec.Headers)
	if err != nil {
		return nil, err
	}
	ev := &QueueEvent{
		Time:    spec.Time,
		Seq:     seq,
		Kind:    spec.Kind,
		Request: spec.Request,
		Data:    spec.Data,
		Status:  status,
		Headers: headers,
		Reason:  spec.Reason,
		Label:   spec.Label,
		Create:  spec.Create,
	}
	s.MaxSeq = seq
	if len(s.queue) == 0 {
		s.queue = append(s.queue, ev)
		return ev, nil
	}
	// Insert in (time, seq) order. seq is unique, so no tie-breaking is needed.
	i := sort.Search(len(s.queue), func(i int) bool {
		q := s.queue[i]
		if q.Time != ev.Time {
			return q.Time > ev.Time
		}
		return q.Seq > ev.Seq
	})
	s.queue = append(s.queue, nil)
	copy(s.queue[i+1:], s.queue[i:])
	s.queue[i] = ev
	return ev, nil
}

// NextDue returns the first event whose virtual time is not after until.
func (s *Scheduler) NextDue(until int64) *QueueEvent {
	if len(s.queue) == 0 || s.queue[0].Time > until {
		return nil
	}
	return s.queue[0]
}

// Pop removes and returns the first queued event.
func (s *Scheduler) Pop() *QueueEvent {
	if len(s.queue) == 0 {
		return nil
	}
	ev := s.queue[0]
	s.queue = s.queue[1:]
	return ev
}

// RemoveRequest revokes every still-pending event for request id and reports
// how many were removed. Bytes that were already delivered are not touched.
func (s *Scheduler) RemoveRequest(id string) int {
	kept := s.queue[:0]
	removed := 0
	for _, ev := range s.queue {
		if ev.Request == id {
			removed++
			continue
		}
		kept = append(kept, ev)
	}
	s.queue = kept
	return removed
}

// Pending returns a copy of the queue in execution order.
func (s *Scheduler) Pending() []*QueueEvent {
	out := make([]*QueueEvent, len(s.queue))
	copy(out, s.queue)
	return out
}

func parseHeaders(raw json.RawMessage) ([]HeaderState, error) {
	if len(raw) == 0 || string(raw) == "null" {
		return nil, nil
	}
	var obj map[string]string
	if err := json.Unmarshal(raw, &obj); err == nil {
		out := make([]HeaderState, 0, len(obj))
		for k, v := range obj {
			out = append(out, HeaderState{Name: strings.ToLower(k), Value: v})
		}
		sort.Slice(out, func(i, j int) bool { return out[i].Name < out[j].Name })
		return out, nil
	}
	var list []HeaderState
	if err := json.Unmarshal(raw, &list); err != nil {
		return nil, fmt.Errorf("headers must be an object or an array of {name,value}: %w", err)
	}
	for i := range list {
		list[i].Name = strings.ToLower(list[i].Name)
	}
	sort.Slice(list, func(i, j int) bool {
		if list[i].Name != list[j].Name {
			return list[i].Name < list[j].Name
		}
		return list[i].Value < list[j].Value
	})
	return list, nil
}
