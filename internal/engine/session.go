package engine

import (
	"encoding/json"
	"fmt"
)

// Download page lifecycle states.
const (
	StateIdle      = "idle"
	StateLoading   = "loading"
	StateFailed    = "failed"
	StateCancelled = "cancelled"
	StateCompleted = "completed"
)

// Event kinds understood by the virtual network.
const (
	KindHeaders    = "headers"
	KindChunk      = "chunk"
	KindDisconnect = "disconnect"
	KindComplete   = "complete"
)

// ChunkState is one byte block that actually reached the page. Text is the
// display content; Bytes is the number of UTF-8 bytes delivered, shown as
// "已确认字节". Nothing here is synthesized: the page renders what arrived.
type ChunkState struct {
	Time  int64  `json:"time"`
	Seq   int64  `json:"seq"`
	Text  string `json:"text"`
	Bytes int    `json:"bytes"`
}

// RequestState is the full recorded state of one virtual download request.
type RequestState struct {
	ID             string        `json:"id"`
	Status         string        `json:"status"`
	ResponseStatus int           `json:"responseStatus,omitempty"`
	Received       string        `json:"received"`
	ReceivedBytes  int           `json:"receivedBytes"`
	Headers        []HeaderState `json:"headers"`
	Chunks         []ChunkState  `json:"chunks"`
	Error          string        `json:"error,omitempty"`
	Completed      bool          `json:"completed"`
}

// PageView is exactly what the example download page renders. There is no
// synthetic progress bar: received bytes only count chunks applied to the
// current, still-loading request.
type PageView struct {
	RequestID      string        `json:"requestId"`
	Status         string        `json:"status"`
	ResponseStatus int           `json:"responseStatus,omitempty"`
	Received       string        `json:"received"`
	ReceivedBytes  int           `json:"receivedBytes"`
	Headers        []HeaderState `json:"headers"`
	Chunks         []ChunkState  `json:"chunks"`
	Error          string        `json:"error,omitempty"`
	// IgnoredLateCompletions counts complete events that targeted a request
	// that is no longer current (or no longer loading).
	IgnoredLateCompletions int `json:"ignoredLateCompletions"`
}

// ExecutedEvent is one queue entry that was executed by an advance.
type ExecutedEvent struct {
	Time    int64  `json:"time"`
	Seq     int64  `json:"seq"`
	Kind    string `json:"kind"`
	Request string `json:"request"`
	Label   string `json:"label,omitempty"`
	Applied bool   `json:"applied"`
	Reason  string `json:"reason,omitempty"`
}

// IgnoredEvent records a due event that was not applied because it targeted a
// request that is no longer current or no longer loading.
type IgnoredEvent struct {
	Time    int64  `json:"time"`
	Seq     int64  `json:"seq"`
	Kind    string `json:"kind"`
	Request string `json:"request"`
	Reason  string `json:"reason"`
}

// Action is one mutating UI operation. The server journals these so Replay can
// rebuild the session from its very beginning.
type Action struct {
	Op      string      `json:"op"`
	Time    *int64      `json:"time,omitempty"`
	Request string      `json:"request,omitempty"`
	Events  []EventSpec `json:"events,omitempty"`
}

// Snapshot is a deterministic UI-state capture taken after each advance.
type Snapshot struct {
	Clock    int64          `json:"clock"`
	Page     PageView       `json:"page"`
	Requests []RequestState `json:"requests"`
}

// Session is one independent virtual network: its own clock, queue, page and
// request history. No mutable state is shared between sessions.
//
// pageCurrent names the request the example page is showing. The page view is
// always derived from that request's recorded state, so bytes shown on the
// page are exactly bytes applied to the current request; nothing is duplicated.
type Session struct {
	ID          string
	clock       int64
	sched       *Scheduler
	pageCurrent string
	ignoredLate int
	requests    map[string]*RequestState
	order       []string
	executed    []ExecutedEvent
	ignored     []IgnoredEvent
	snaps       []Snapshot
	journal     []Action
	replaying   bool
	replays     int
}

func NewSession(id string) *Session {
	return &Session{
		ID:       id,
		sched:    NewScheduler(),
		requests: make(map[string]*RequestState),
	}
}

// Apply validates and applies one action, updating the journal unless this is
// a replay run.
func (s *Session) Apply(a Action) ([]ExecutedEvent, error) {
	executed, err := s.apply(a)
	if err != nil {
		return nil, err
	}
	if !s.replaying && (a.Op == "schedule" || a.Op == "retry" || a.Op == "request" || a.Op == "cancel" || a.Op == "advance") {
		s.journal = append(s.journal, cloneAction(a))
	}
	return executed, nil
}

func (s *Session) apply(a Action) ([]ExecutedEvent, error) {
	switch a.Op {
	case "schedule":
		return nil, s.scheduleAll(a.Events)
	case "retry", "request":
		if a.Request == "" {
			return nil, fmt.Errorf("%s requires a request id", a.Op)
		}
		// Validate before mutating so a bad event list cannot leave a half-created
		// request that the journal never recorded (which would break replay).
		if len(a.Events) > 0 {
			if err := validateAll(a.Events); err != nil {
				return nil, err
			}
		}
		if _, exists := s.requests[a.Request]; exists {
			return nil, fmt.Errorf("request %q already exists", a.Request)
		}
		s.startRequest(a.Request)
		if len(a.Events) > 0 {
			return nil, s.scheduleValidated(a.Events)
		}
		return nil, nil
	case "cancel":
		if a.Request == "" {
			return nil, fmt.Errorf("cancel requires a request id")
		}
		req, ok := s.requests[a.Request]
		if !ok {
			return nil, fmt.Errorf("cancel: unknown request %q", a.Request)
		}
		req.Status = StateCancelled
		req.Completed = false
		req.Error = ""
		s.sched.RemoveRequest(a.Request)
		return nil, nil
	case "advance":
		if a.Time == nil {
			return nil, fmt.Errorf("advance requires a time")
		}
		return s.advance(*a.Time)
	case "replay":
		return nil, s.replay()
	case "pause", "refresh", "state":
		// UI-level no-ops: neither pause nor refreshing the panel may move the
		// virtual clock or execute events.
		return nil, nil
	default:
		return nil, fmt.Errorf("unknown op %q", a.Op)
	}
}

func (s *Session) scheduleAll(specs []EventSpec) error {
	if len(specs) == 0 {
		return fmt.Errorf("schedule requires at least one event")
	}
	if err := validateAll(specs); err != nil {
		return err
	}
	return s.scheduleValidated(specs)
}

// validateAll checks a whole batch before any mutation. Scheduler.Schedule
// performs the same checks, so a validated batch never fails partway through.
func validateAll(specs []EventSpec) error {
	for i, spec := range specs {
		if err := validateSpec(spec); err != nil {
			return fmt.Errorf("events[%d]: %w", i, err)
		}
	}
	return nil
}

// scheduleValidated inserts specs that have already passed validateAll.
func (s *Session) scheduleValidated(specs []EventSpec) error {
	for i, spec := range specs {
		if _, err := s.sched.Schedule(spec); err != nil {
			return fmt.Errorf("events[%d]: %w", i, err)
		}
	}
	return nil
}

func (s *Session) startRequest(id string) error {
	if id == "" {
		return fmt.Errorf("request id must not be empty")
	}
	if _, exists := s.requests[id]; exists {
		return fmt.Errorf("request %q already exists", id)
	}
	s.requests[id] = &RequestState{ID: id, Status: StateLoading, Headers: []HeaderState{}, Chunks: []ChunkState{}}
	s.order = append(s.order, id)
	// Switching the current request id immediately invalidates every pending
	// UI completion notification belonging to the previous id. The page view
	// becomes the new request's (still empty) state.
	s.pageCurrent = id
	s.ignoredLate = 0
	return nil
}

// advance moves the virtual clock to target and executes only events due by
// target. Events created while an event executes receive a larger seq and are
// therefore ordered after every event already present in the queue.
func (s *Session) advance(target int64) ([]ExecutedEvent, error) {
	if target < 0 {
		return nil, fmt.Errorf("time must be a non-negative integer, got %d", target)
	}
	if target < s.clock {
		return nil, fmt.Errorf("cannot move the virtual clock backwards from %d to %d", s.clock, target)
	}
	s.clock = target
	var out []ExecutedEvent
	for {
		ev := s.sched.NextDue(target)
		if ev == nil {
			break
		}
		s.sched.Pop()
		rec := s.execute(ev)
		out = append(out, rec)
		s.executed = append(s.executed, rec)
	}
	s.snaps = append(s.snaps, s.snapshot())
	return out, nil
}

func (s *Session) execute(ev *QueueEvent) ExecutedEvent {
	rec := ExecutedEvent{Time: ev.Time, Seq: ev.Seq, Kind: ev.Kind, Request: ev.Request, Label: ev.Label}
	// Events created here get seq numbers larger than everything already
	// queued, including events at the same virtual time.
	for _, spec := range ev.Create {
		if _, err := s.sched.Schedule(spec); err != nil {
			rec.Reason = "create " + err.Error()
			return rec
		}
	}
	// Schedule already validated the spec when it was queued; re-checking here
	// would only duplicate work.
	req, known := s.requests[ev.Request]
	reason := ""
	switch {
	case !known:
		reason = "unknown request " + ev.Request
	case s.pageCurrent != ev.Request:
		reason = "request is no longer current"
	case req.Status != StateLoading:
		reason = "request is " + req.Status + ", not loading"
	}
	if reason != "" {
		rec.Reason = reason
		s.ignored = append(s.ignored, IgnoredEvent{Time: ev.Time, Seq: ev.Seq, Kind: ev.Kind, Request: ev.Request, Reason: reason})
		if ev.Kind == KindComplete {
			s.ignoredLate++
		}
		return rec
	}
	rec.Applied = true
	switch ev.Kind {
	case KindHeaders:
		req.ResponseStatus = ev.Status
		req.Headers = append([]HeaderState{}, ev.Headers...)
	case KindChunk:
		n := len([]byte(ev.Data))
		chunk := ChunkState{Time: ev.Time, Seq: ev.Seq, Text: ev.Data, Bytes: n}
		req.Chunks = append(req.Chunks, chunk)
		req.Received += ev.Data
		req.ReceivedBytes += n
	case KindDisconnect:
		req.Status = StateFailed
		req.Completed = false
		req.Error = ev.Reason
		if req.Error == "" {
			req.Error = "连接已断开"
		}
	case KindComplete:
		req.Status = StateCompleted
		req.Completed = true
		req.Error = ""
	}
	return rec
}

// pageView projects the current request's recorded state onto the example
// page. The page never owns a second copy of received bytes.
func (s *Session) pageView() PageView {
	p := PageView{Status: StateIdle, Headers: []HeaderState{}, Chunks: []ChunkState{}, IgnoredLateCompletions: s.ignoredLate}
	if s.pageCurrent == "" {
		return p
	}
	r, ok := s.requests[s.pageCurrent]
	if !ok {
		return p
	}
	return PageView{
		RequestID:              r.ID,
		Status:                 r.Status,
		ResponseStatus:         r.ResponseStatus,
		Received:               r.Received,
		ReceivedBytes:          r.ReceivedBytes,
		Headers:                append([]HeaderState{}, r.Headers...),
		Chunks:                 append([]ChunkState{}, r.Chunks...),
		Error:                  r.Error,
		IgnoredLateCompletions: s.ignoredLate,
	}
}

func (s *Session) snapshot() Snapshot {
	return Snapshot{Clock: s.clock, Page: s.pageView(), Requests: s.requestList()}
}

func (s *Session) requestList() []RequestState {
	out := make([]RequestState, 0, len(s.order))
	for _, id := range s.order {
		r := s.requests[id]
		out = append(out, RequestState{
			ID:             r.ID,
			Status:         r.Status,
			ResponseStatus: r.ResponseStatus,
			Received:       r.Received,
			ReceivedBytes:  r.ReceivedBytes,
			Headers:        append([]HeaderState{}, r.Headers...),
			Chunks:         append([]ChunkState{}, r.Chunks...),
			Error:          r.Error,
			Completed:      r.Completed,
		})
	}
	return out
}

// replay rebuilds the session from action 1 by re-applying the whole journal.
// It verifies that the rebuilt UI-state snapshot sequence is identical, then
// adopts the rebuilt state and returns a comparison report.
func (s *Session) replay() error {
	actions := append([]Action{}, s.journal...)
	fresh := NewSession(s.ID)
	fresh.replaying = true
	for i, a := range actions {
		if _, err := fresh.apply(a); err != nil {
			return fmt.Errorf("replay action %d (%s): %w", i, a.Op, err)
		}
	}
	fresh.replaying = false
	if len(fresh.snaps) != len(s.snaps) || !snapshotsEqual(fresh.snaps, s.snaps) {
		return fmt.Errorf("replay produced a different UI-state sequence (%d vs %d snapshots)", len(fresh.snaps), len(s.snaps))
	}
	s.clock = fresh.clock
	s.sched = fresh.sched
	s.pageCurrent = fresh.pageCurrent
	s.ignoredLate = fresh.ignoredLate
	s.requests = fresh.requests
	s.order = fresh.order
	s.executed = fresh.executed
	s.ignored = fresh.ignored
	s.snaps = fresh.snaps
	s.journal = actions
	s.replays++
	return nil
}

func snapshotsEqual(a, b []Snapshot) bool {
	for i := range a {
		ba, _ := json.Marshal(a[i])
		bb, _ := json.Marshal(b[i])
		if string(ba) != string(bb) {
			return false
		}
	}
	return true
}

func cloneAction(a Action) Action {
	cp := a
	if a.Time != nil {
		t := *a.Time
		cp.Time = &t
	}
	cp.Events = append([]EventSpec{}, a.Events...)
	return cp
}

func clonePage(p PageView) PageView {
	cp := p
	cp.Headers = append([]HeaderState{}, p.Headers...)
	cp.Chunks = append([]ChunkState{}, p.Chunks...)
	return cp
}

func validateSpec(spec EventSpec) error {
	switch spec.Kind {
	case KindHeaders, KindChunk, KindDisconnect, KindComplete:
	default:
		return fmt.Errorf("unknown event kind %q", spec.Kind)
	}
	if spec.Request == "" {
		return fmt.Errorf("event kind %q requires a request id", spec.Kind)
	}
	if spec.Kind == KindChunk && spec.Data == "" {
		return fmt.Errorf("chunk requires non-empty data")
	}
	if spec.Time < 0 {
		return fmt.Errorf("time must be a non-negative integer, got %d", spec.Time)
	}
	if spec.Seq != nil && *spec.Seq < 0 {
		return fmt.Errorf("event seq must be a non-negative integer, got %d", *spec.Seq)
	}
	if spec.Status != nil && (*spec.Status < 100 || *spec.Status > 599) {
		return fmt.Errorf("event status must be between 100 and 599, got %d", *spec.Status)
	}
	if len(spec.Headers) > 0 {
		if _, err := parseHeaders(spec.Headers); err != nil {
			return err
		}
	}
	return nil
}

// Marshal renders the session's public view as JSON.
func (s *Session) Marshal() json.RawMessage {
	type state struct {
		Session   string          `json:"session"`
		Clock     int64           `json:"clock"`
		Page      PageView        `json:"page"`
		Requests  []RequestState  `json:"requests"`
		Pending   []*QueueEvent   `json:"pending"`
		Executed  []ExecutedEvent `json:"executed"`
		Ignored   []IgnoredEvent  `json:"ignored"`
		Snapshots []Snapshot      `json:"snapshots"`
		Journal   []Action        `json:"journal"`
		Replays   int             `json:"replays"`
	}
	page := s.pageView()
	st := state{
		Session:   s.ID,
		Clock:     s.clock,
		Page:      page,
		Requests:  s.requestList(),
		Pending:   s.sched.Pending(),
		Executed:  append([]ExecutedEvent{}, s.executed...),
		Ignored:   append([]IgnoredEvent{}, s.ignored...),
		Snapshots: append([]Snapshot{}, s.snaps...),
		Journal:   append([]Action{}, s.journal...),
		Replays:   s.replays,
	}
	b, err := json.Marshal(st)
	if err != nil {
		b, _ = json.Marshal(map[string]string{"error": err.Error()})
	}
	return b
}

// SimulateQueue is the pure scheduler projection used by the normal case. It
// shares the Scheduler with real sessions so ordering and seq rules cannot
// diverge between the test projection and the application.
func SimulateQueue(specs []EventSpec, until int64) ([]ExecutedEvent, error) {
	sch := NewScheduler()
	for i, spec := range specs {
		if _, err := sch.Schedule(spec); err != nil {
			return nil, fmt.Errorf("specs[%d]: %w", i, err)
		}
	}
	var out []ExecutedEvent
	for {
		ev := sch.NextDue(until)
		if ev == nil {
			break
		}
		sch.Pop()
		for _, c := range ev.Create {
			if _, err := sch.Schedule(c); err != nil {
				return nil, err
			}
		}
		out = append(out, ExecutedEvent{Time: ev.Time, Seq: ev.Seq, Kind: ev.Kind, Request: ev.Request, Label: ev.Label})
	}
	return out, nil
}
