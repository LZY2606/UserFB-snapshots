package sim

import (
	"encoding/json"
	"errors"
	"fmt"
)

// Script is the declarative fixture for one drill session. Each request plan
// lists that request's own transport events, with times relative to the moment
// the request is started. A plan's remaining events are revoked when its
// request is cancelled. Events marked unowned (e.g. a late reply that arrives
// after the request was already cancelled) survive cancellation.
type Script struct {
	Start RequestPlan `json:"start"`
	Retry RequestPlan `json:"retry"`
}

// RequestPlan is the response schedule for one request.
type RequestPlan struct {
	RequestID string        `json:"requestId"`
	Events    []ScriptEvent `json:"events"`
}

// ScriptEvent schedules one transport event for its owning request.
type ScriptEvent struct {
	Time    int64             `json:"time"`
	Action  string            `json:"action"` // headers | chunk | abort | complete
	Headers map[string]string `json:"headers,omitempty"`
	Data    string            `json:"data,omitempty"`
	Reason  string            `json:"reason,omitempty"`
	// Owned defaults to true. Set false to model a late reply that cancellation
	// must not revoke.
	Owned *bool `json:"owned,omitempty"`
}

func plan(requestID string, events ...ScriptEvent) RequestPlan {
	return RequestPlan{RequestID: requestID, Events: events}
}

// DefaultScript reproduces "download breaks halfway, then a stale reply
// arrives after the retry". r1 streams two chunks, then aborts at 40 ms. A
// late, unowned completion for r1 is due at 60 ms; because it is not owned by
// r1 it survives cancellation and arrives after r2 has taken over the page.
// r2's plan is relative to the retry, which the demo performs at 40 ms.
func DefaultScript() Script {
	no := false
	return Script{
		Start: plan("r1",
			ScriptEvent{Time: 10, Action: "headers", Headers: map[string]string{"Content-Type": "text/plain", "Content-Length": "9"}},
			ScriptEvent{Time: 20, Action: "chunk", Data: "hello "},
			ScriptEvent{Time: 30, Action: "chunk", Data: "wor"},
			ScriptEvent{Time: 40, Action: "abort", Reason: "connection reset by peer"},
			ScriptEvent{Time: 60, Action: "complete", Owned: &no},
		),
		Retry: plan("r2",
			ScriptEvent{Time: 0, Action: "headers", Headers: map[string]string{"Content-Type": "text/plain", "Content-Length": "13"}},
			ScriptEvent{Time: 10, Action: "chunk", Data: "retry "},
			ScriptEvent{Time: 20, Action: "chunk", Data: "payload"},
			ScriptEvent{Time: 30, Action: "complete"},
		),
	}
}

func (p *RequestPlan) normalize(kind string) error {
	if p.RequestID == "" {
		return fmt.Errorf("%s plan needs requestId", kind)
	}
	for i := range p.Events {
		e := &p.Events[i]
		if e.Time < 0 {
			return fmt.Errorf("%s event %d: time must be a non-negative integer millisecond", kind, i)
		}
		switch e.Action {
		case "headers", "chunk", "abort", "complete":
		default:
			return fmt.Errorf("%s event %d has unknown action %q", kind, i, e.Action)
		}
		if e.Action == "chunk" && e.Data == "" {
			return fmt.Errorf("%s event %d: chunk needs data", kind, i)
		}
		if e.Owned == nil {
			owned := true
			e.Owned = &owned
		}
	}
	return nil
}

func (s *Script) normalize() error {
	if s.Start.RequestID == "" {
		s.Start = DefaultScript().Start
	}
	if s.Retry.RequestID == "" {
		s.Retry = DefaultScript().Retry
	}
	if err := s.Start.normalize("start"); err != nil {
		return err
	}
	cur := s.Start.RequestID
	seen := map[string]bool{cur: true}
	if seen[s.Retry.RequestID] {
		return fmt.Errorf("retry requestId %q duplicates the start requestId", s.Retry.RequestID)
	}
	return s.Retry.normalize("retry")
}

// ParseScript decodes and validates a user-supplied script.
func ParseScript(raw []byte) (Script, error) {
	var s Script
	if err := json.Unmarshal(raw, &s); err != nil {
		return Script{}, fmt.Errorf("invalid script JSON: %w", err)
	}
	if err := s.normalize(); err != nil {
		return Script{}, err
	}
	return s, nil
}

// MustDefaultScript returns a validated copy of the built-in demo script.
func MustDefaultScript() Script {
	s := DefaultScript()
	if err := s.normalize(); err != nil {
		panic(err)
	}
	return s
}

// ErrAlreadyStarted is returned by Start when a download is already in flight.
var ErrAlreadyStarted = errors.New("a download is already in progress; cancel it or wait")
