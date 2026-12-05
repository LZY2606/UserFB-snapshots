package sim

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"sort"
	"sync"
)

// Page statuses shown by the sample download page.
const (
	StatusIdle      = "idle"
	StatusLoading   = "loading"
	StatusFailed    = "failed"
	StatusCancelled = "cancelled"
	StatusCompleted = "completed"
)

// Request statuses. A request that is still in flight can be superseded when
// the page switches to a new request ID.
const (
	ReqLoading   = "loading"
	ReqCompleted = "completed"
	ReqFailed    = "failed"
	ReqCancelled = "cancelled"
)

type RequestState struct {
	ID              string            `json:"id"`
	Status          string            `json:"status"`
	Received        string            `json:"received"`
	ConfirmedBytes  int               `json:"confirmedBytes"`
	Headers         map[string]string `json:"headers"`
	HeadersReceived bool              `json:"headersReceived"`
	Error           string            `json:"error"`
	CompletedSeq    int64             `json:"completedSeq,omitempty"`
}

type Receipt struct {
	Seq       int64  `json:"seq"`
	Time      int64  `json:"time"`
	Kind      Kind   `json:"kind"`
	RequestID string `json:"requestId"`
	Outcome   string `json:"outcome"`
	Detail    string `json:"detail,omitempty"`
}

type StaleNote struct {
	Seq       int64  `json:"seq"`
	Time      int64  `json:"time"`
	RequestID string `json:"requestId"`
	CurrentID string `json:"currentRequest"`
	Reason    string `json:"reason"`
}

type Snapshot struct {
	Step             int               `json:"step"`
	Clock            int64             `json:"clock"`
	PageStatus       string            `json:"pageStatus"`
	CurrentRequest   string            `json:"currentRequest"`
	Requests         []RequestState    `json:"requests"`
	Received         string            `json:"received"`
	ConfirmedBytes   int               `json:"confirmedBytes"`
	Headers          map[string]string `json:"headers"`
	Error            string            `json:"error"`
	Pending          int               `json:"pending"`
	Executed         int               `json:"executed"`
	StaleCompletions int               `json:"staleCompletions"`
}

type Action struct {
	Type      string `json:"type"`
	To        *int64 `json:"to,omitempty"`
	By        *int64 `json:"by,omitempty"`
	RequestID string `json:"requestId,omitempty"`
}

type Session struct {
	mu           sync.Mutex
	ID           string
	script       Script
	sched        *Scheduler
	reqs         map[string]*RequestState
	order        []string
	current      string
	status       string
	receipt      []Receipt
	stale        []StaleNote
	actions      []Action
	seqLog       []Snapshot
	nextReq      int
	paused       bool
	executed     int
	probeCreates map[string][]ProbeEntry
}

// NewSession builds an independent virtual network with its own clock, queue,
// requests and replay history.
func NewSession(script Script) (*Session, error) {
	if err := script.normalize(); err != nil {
		return nil, err
	}
	id, err := randomID()
	if err != nil {
		return nil, err
	}
	s := &Session{ID: id, script: script, sched: newScheduler(), reqs: map[string]*RequestState{}, status: StatusIdle}
	s.recordLocked()
	return s, nil
}

func randomID() (string, error) {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(b[:]), nil
}

func (s *Session) resetLocked() {
	s.sched = newScheduler()
	s.reqs = map[string]*RequestState{}
	s.order = nil
	s.current = ""
	s.status = StatusIdle
	s.receipt = nil
	s.stale = nil
	s.nextReq = 0
	s.paused = false
	s.executed = 0
	s.seqLog = nil
}

func (s *Session) recordLocked() {
	s.seqLog = append(s.seqLog, s.snapshotLocked())
}

func copyHeaders(in map[string]string) map[string]string {
	out := make(map[string]string, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func (s *Session) snapshotLocked() Snapshot {
	reqs := make([]RequestState, 0, len(s.order))
	for _, id := range s.order {
		req := *s.reqs[id]
		req.Headers = copyHeaders(req.Headers)
		reqs = append(reqs, req)
	}
	snap := Snapshot{
		Step:             len(s.seqLog),
		Clock:            s.sched.Now(),
		PageStatus:       s.status,
		CurrentRequest:   s.current,
		Requests:         reqs,
		Headers:          map[string]string{},
		Pending:          len(s.sched.Queue()),
		Executed:         s.executed,
		StaleCompletions: len(s.stale),
	}
	if cur := s.reqs[s.current]; cur != nil {
		snap.Received = cur.Received
		snap.ConfirmedBytes = cur.ConfirmedBytes
		snap.Headers = copyHeaders(cur.Headers)
		snap.Error = cur.Error
	}
	return snap
}

func (s *Session) Snapshot() Snapshot {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.snapshotLocked()
}

// State returns a full read-only view for the scheduling panel. It never
// advances the clock.
type State struct {
	ID       string         `json:"id"`
	Clock    int64          `json:"clock"`
	Page     string         `json:"pageStatus"`
	Current  string         `json:"currentRequest"`
	Requests []RequestState `json:"requests"`
	Queue    []Event        `json:"queue"`
	Receipts []Receipt      `json:"receipts"`
	Stale    []StaleNote    `json:"stale"`
	Paused   bool           `json:"paused"`
	Actions  []Action       `json:"actions"`
	Sequence []Snapshot     `json:"sequence"`
}

func (s *Session) State() State {
	s.mu.Lock()
	defer s.mu.Unlock()
	q := s.sched.Queue()
	reqs := make([]RequestState, 0, len(s.order))
	for _, id := range s.order {
		req := *s.reqs[id]
		req.Headers = copyHeaders(req.Headers)
		reqs = append(reqs, req)
	}
	receipts := append([]Receipt{}, s.receipt...)
	stale := append([]StaleNote{}, s.stale...)
	actions := append([]Action{}, s.actions...)
	sequence := append([]Snapshot{}, s.seqLog...)
	return State{
		ID: s.ID, Clock: s.sched.Now(), Page: s.status, Current: s.current,
		Requests: reqs, Queue: q, Receipts: receipts,
		Stale: stale, Paused: s.paused,
		Actions: actions, Sequence: sequence,
	}
}

func (s *Session) newRequestLocked(id string) *RequestState {
	if id == "" {
		s.nextReq++
		id = fmt.Sprintf("req-%d", s.nextReq)
	}
	for s.reqs[id] != nil {
		s.nextReq++
		id = fmt.Sprintf("req-%d", s.nextReq)
	}
	r := &RequestState{ID: id, Status: ReqLoading, Headers: map[string]string{}}
	s.reqs[id] = r
	s.order = append(s.order, id)
	return r
}

func (s *Session) Start(requestID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.startLocked(requestID)
}

func (s *Session) startLocked(requestID string) error {
	if s.status == StatusLoading {
		return ErrAlreadyStarted
	}
	if requestID == "" {
		requestID = s.script.Start.RequestID
	}
	r := s.newRequestLocked(requestID)
	s.current = r.ID
	s.status = StatusLoading
	if err := s.schedulePlanLocked(r.ID, s.script.Start); err != nil {
		// roll back the request so a rejected start leaves the session unchanged
		delete(s.reqs, r.ID)
		s.order = s.order[:len(s.order)-1]
		s.current = ""
		s.status = StatusIdle
		return err
	}
	s.actions = append(s.actions, Action{Type: "start", RequestID: r.ID})
	s.recordLocked()
	return nil
}

func (s *Session) schedulePlanLocked(reqID string, p RequestPlan) error {
	base := s.sched.Now()
	for _, ev := range p.Events {
		owned := true
		if ev.Owned != nil {
			owned = *ev.Owned
		}
		e := Event{
			Time: base + ev.Time, Kind: Kind(ev.Action), RequestID: reqID,
			Data: ev.Data, Reason: ev.Reason, Headers: ev.Headers, Owned: owned,
		}
		if _, err := s.sched.scheduleAuto(e, base); err != nil {
			return err
		}
	}
	return nil
}

func (s *Session) scheduleRetryLocked(reqID string, p RequestPlan) error {
	return s.schedulePlanLocked(reqID, p)
}

func (s *Session) Retry(requestID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.retryLocked(requestID)
}

func (s *Session) retryLocked(requestID string) error {
	if s.current == "" {
		return errors.New("no request to retry yet; start a download first")
	}
	cur := s.reqs[s.current]
	if cur.Status == ReqLoading {
		return errors.New("the current request is still in flight; cancel it before retrying")
	}
	if cur.Status != ReqFailed && cur.Status != ReqCancelled {
		return fmt.Errorf("only a failed or cancelled request can be retried (current is %s)", cur.Status)
	}
	if requestID == "" {
		requestID = s.script.Retry.RequestID
	}
	r := s.newRequestLocked(requestID)
	s.current = r.ID
	s.status = StatusLoading
	if err := s.scheduleRetryLocked(r.ID, s.script.Retry); err != nil {
		delete(s.reqs, r.ID)
		s.order = s.order[:len(s.order)-1]
		s.current = ""
		return err
	}
	s.actions = append(s.actions, Action{Type: "retry", RequestID: r.ID})
	s.recordLocked()
	return nil
}

func (s *Session) Cancel(requestID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.cancelLocked(requestID)
}

func (s *Session) cancelLocked(requestID string) error {
	if requestID == "" {
		requestID = s.current
	}
	r := s.reqs[requestID]
	if r == nil {
		return fmt.Errorf("unknown request %q", requestID)
	}
	if r.Status == ReqCancelled || r.Status == ReqCompleted {
		return fmt.Errorf("request %q is already %s", requestID, r.Status)
	}
	r.Status = ReqCancelled
	r.Error = "cancelled by user"
	removed := s.sched.removeWhere(func(ev Event) bool { return ev.Owned && ev.RequestID == requestID })
	if requestID == s.current {
		s.status = StatusCancelled
	}
	s.actions = append(s.actions, Action{Type: "cancel", RequestID: requestID})
	s.receipt = append(s.receipt, Receipt{Seq: 0, Time: s.sched.Now(), Kind: "cancel", RequestID: requestID, Outcome: "revoked-events", Detail: fmt.Sprintf("%d pending events revoked", removed)})
	s.recordLocked()
	return nil
}

func (s *Session) NextDue() (int64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	q := s.sched.Queue()
	if len(q) == 0 {
		return 0, false
	}
	return q[0].Time, true
}

// Advance executes only events that are due by target, ordered by (time, seq).
// Events created during execution are numbered after everything already queued.
func (s *Session) Advance(target int64) ([]Snapshot, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.paused {
		return nil, errors.New("scheduler is paused; advancing does not progress virtual time while paused")
	}
	if target < s.sched.Now() {
		return nil, fmt.Errorf("cannot advance backwards: clock is %d, target is %d", s.sched.Now(), target)
	}
	return s.advanceLocked(target, true)
}

func (s *Session) AdvanceBy(by int64) ([]Snapshot, error) {
	if by < 0 {
		return nil, errors.New("advance amount must be non-negative")
	}
	s.mu.Lock()
	now := s.sched.Now()
	s.mu.Unlock()
	return s.Advance(now + by)
}

// advanceLocked runs due events and returns the state-sequence entries created.
// When recordActions is true the resolved target is stored for replay.
func (s *Session) advanceLocked(target int64, recordActions bool) ([]Snapshot, error) {
	startLen := len(s.seqLog)
	if recordActions {
		t := target
		s.actions = append(s.actions, Action{Type: "advance", To: &t})
	}
	for {
		ev, ok := s.sched.popEarliestDue(target)
		if !ok {
			break
		}
		// The virtual clock reaches the event's timestamp before it runs.
		s.sched.now = ev.Time
		s.executed++
		s.applyLocked(ev)
		s.recordLocked()
	}
	if s.sched.Now() < target {
		s.sched.now = target
		s.recordLocked()
	}
	return append([]Snapshot(nil), s.seqLog[startLen:]...), nil
}

func (s *Session) applyLocked(ev Event) {
	r := s.reqs[ev.RequestID]
	receipt := Receipt{Seq: ev.Seq, Time: ev.Time, Kind: ev.Kind, RequestID: ev.RequestID}
	if r == nil {
		receipt.Outcome = "ignored-unknown-request"
		s.receipt = append(s.receipt, receipt)
		return
	}
	switch ev.Kind {
	case KindHeaders:
		if r.Status != ReqLoading {
			receipt.Outcome = "ignored-not-loading"
			break
		}
		for k, v := range ev.Headers {
			r.Headers[k] = v
		}
		r.HeadersReceived = true
		receipt.Outcome = "headers"
		receipt.Detail = fmt.Sprintf("%d response headers", len(ev.Headers))
	case KindChunk:
		if r.Status != ReqLoading {
			receipt.Outcome = "ignored-not-loading"
			break
		}
		r.Received += ev.Data
		r.ConfirmedBytes += len(ev.Data)
		receipt.Outcome = "delivered"
		receipt.Detail = fmt.Sprintf("%d bytes, confirmed=%d", len(ev.Data), r.ConfirmedBytes)
	case KindAbort:
		if r.Status != ReqLoading {
			receipt.Outcome = "ignored-not-loading"
			break
		}
		// The transport broke. Bytes already delivered stay delivered; the
		// request's other events are NOT cancelled here, because cancellation
		// is only what the user explicitly does.
		r.Status = ReqFailed
		r.Error = ev.Reason
		if ev.Reason == "" {
			r.Error = "connection aborted"
		}
		receipt.Outcome = "aborted"
		receipt.Detail = fmt.Sprintf("%s; confirmed=%d", r.Error, r.ConfirmedBytes)
		if s.current == r.ID && s.status == StatusLoading {
			s.status = StatusFailed
		}
	case KindComplete:
		s.applyCompleteLocked(r, ev, &receipt)
	default:
		receipt.Outcome = "ignored-unknown-kind"
	}
	s.receipt = append(s.receipt, receipt)
}

func (s *Session) applyCompleteLocked(r *RequestState, ev Event, receipt *Receipt) {
	if r.Status == ReqCancelled || r.Status == ReqFailed {
		receipt.Outcome = "stale-completion"
		s.stale = append(s.stale, StaleNote{Seq: ev.Seq, Time: ev.Time, RequestID: r.ID, CurrentID: s.current, Reason: "request was " + r.Status})
		return
	}
	if r.ID != s.current || s.status != StatusLoading {
		receipt.Outcome = "stale-completion"
		s.stale = append(s.stale, StaleNote{Seq: ev.Seq, Time: ev.Time, RequestID: r.ID, CurrentID: s.current, Reason: "UI completion notification invalidated by current request change"})
		// The transport itself finished, but the page is not notified.
		if r.Status == ReqLoading {
			r.Status = ReqCompleted
			r.CompletedSeq = ev.Seq
		}
		return
	}
	r.Status = ReqCompleted
	r.CompletedSeq = ev.Seq
	s.status = StatusCompleted
	receipt.Outcome = "completed"
	receipt.Detail = fmt.Sprintf("confirmed=%d", r.ConfirmedBytes)
}

// InjectLateComplete schedules an unowned completion for a request at the
// current virtual clock, simulating a reply that arrives after its request was
// cancelled or superseded. It is never revoked by cancellation.
func (s *Session) InjectLateComplete(requestID string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.injectLateCompleteLocked(requestID)
}

func (s *Session) injectLateCompleteLocked(requestID string) error {
	if _, ok := s.reqs[requestID]; !ok {
		return fmt.Errorf("unknown request %q", requestID)
	}
	e := Event{Time: s.sched.Now(), Kind: KindComplete, RequestID: requestID, Owned: false}
	if _, err := s.sched.scheduleAuto(e, s.sched.Now()); err != nil {
		return err
	}
	s.actions = append(s.actions, Action{Type: "late-complete", RequestID: requestID})
	s.recordLocked()
	return nil
}

func (s *Session) Pause(paused bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.paused = paused
}

// Replay resets the session to its script's initial state and reapplies the
// recorded user actions. It returns both sequences so callers can assert that
// the UI state sequence is identical.
func (s *Session) Replay() (SequenceReplay, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	original := append([]Snapshot(nil), s.seqLog...)
	log := append([]Action(nil), s.actions...)
	wasPaused := s.paused
	s.resetLocked()
	s.recordLocked()
	for _, a := range log {
		switch a.Type {
		case "start":
			if err := s.startLocked(a.RequestID); err != nil {
				return SequenceReplay{}, err
			}
		case "advance":
			if a.To == nil {
				return SequenceReplay{}, errors.New("replay: advance action missing resolved target")
			}
			if _, err := s.advanceLocked(*a.To, false); err != nil {
				return SequenceReplay{}, err
			}
		case "cancel":
			if err := s.cancelLocked(a.RequestID); err != nil {
				return SequenceReplay{}, err
			}
		case "retry":
			if err := s.retryLocked(a.RequestID); err != nil {
				return SequenceReplay{}, err
			}
		case "late-complete":
			if err := s.injectLateCompleteLocked(a.RequestID); err != nil {
				return SequenceReplay{}, err
			}
		}
	}
	replayed := append([]Snapshot(nil), s.seqLog...)
	s.actions = log      // restore so another replay starts from the same history
	s.paused = wasPaused // the pause switch is UI state, not a recorded action
	return SequenceReplay{Original: original, Replayed: replayed, Identical: sequencesEqual(original, replayed)}, nil
}

type SequenceReplay struct {
	Original  []Snapshot `json:"original"`
	Replayed  []Snapshot `json:"replayed"`
	Identical bool       `json:"identical"`
}

func requestsEqual(a, b RequestState) bool {
	if a.ID != b.ID || a.Status != b.Status || a.Received != b.Received ||
		a.ConfirmedBytes != b.ConfirmedBytes || a.HeadersReceived != b.HeadersReceived ||
		a.Error != b.Error || a.CompletedSeq != b.CompletedSeq {
		return false
	}
	if len(a.Headers) != len(b.Headers) {
		return false
	}
	for k, v := range a.Headers {
		if b.Headers[k] != v {
			return false
		}
	}
	return true
}

func sequencesEqual(a, b []Snapshot) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i].Step != b[i].Step || a[i].Clock != b[i].Clock || a[i].PageStatus != b[i].PageStatus ||
			a[i].CurrentRequest != b[i].CurrentRequest || a[i].Received != b[i].Received ||
			a[i].ConfirmedBytes != b[i].ConfirmedBytes || a[i].Executed != b[i].Executed ||
			a[i].Pending != b[i].Pending || a[i].StaleCompletions != b[i].StaleCompletions {
			return false
		}
		if len(a[i].Requests) != len(b[i].Requests) {
			return false
		}
		for j := range a[i].Requests {
			if !requestsEqual(a[i].Requests[j], b[i].Requests[j]) {
				return false
			}
		}
	}
	return true
}

// Engine owns independent sessions; one session's clock can never advance
// another session's events.
type Engine struct {
	mu       sync.RWMutex
	sessions map[string]*Session
}

func NewEngine() *Engine { return &Engine{sessions: map[string]*Session{}} }

func (e *Engine) Create(script Script) (*Session, error) {
	s, err := NewSession(script)
	if err != nil {
		return nil, err
	}
	e.mu.Lock()
	e.sessions[s.ID] = s
	e.mu.Unlock()
	return s, nil
}

func (e *Engine) Get(id string) (*Session, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	s, ok := e.sessions[id]
	return s, ok
}

func (e *Engine) List() []string {
	e.mu.RLock()
	defer e.mu.RUnlock()
	ids := make([]string, 0, len(e.sessions))
	for id := range e.sessions {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}

// --- Scheduler-probe API -------------------------------------------------
// These methods back the "normal" schedule check: they exercise the same
// (time, seq) queue used by the network transport, with labelled events.

func NewProbeSession() *Session {
	s := &Session{sched: newScheduler(), reqs: map[string]*RequestState{}, status: StatusIdle, probeCreates: map[string][]ProbeEntry{}}
	s.recordLocked()
	return s
}

func (s *Session) LoadProbeQueue(entries []ProbeEntry, creates map[string][]ProbeEntry) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.sched.LoadProbeQueue(entries); err != nil {
		return err
	}
	s.probeCreates = map[string][]ProbeEntry{}
	for label, list := range creates {
		s.probeCreates[label] = append([]ProbeEntry(nil), list...)
	}
	return nil
}

// RunProbes runs the queue up to target and returns the executed probe labels
// in execution order, including their assigned sequence numbers.
func (s *Session) RunProbes(target int64) ([]ProbeEntry, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if target < s.sched.Now() {
		return nil, errors.New("cannot advance backwards")
	}
	var executed []ProbeEntry
	for {
		ev, ok := s.sched.popEarliestDue(target)
		if !ok {
			break
		}
		s.sched.now = ev.Time
		executed = append(executed, ProbeEntry{Time: ev.Time, Seq: ev.Seq, Label: ev.Label})
		for _, c := range s.probeCreates[ev.Label] {
			if c.Time < s.sched.now {
				return nil, fmt.Errorf("created probe %q cannot be scheduled in the past", c.Label)
			}
			created, err := s.sched.scheduleAuto(Event{Time: c.Time, Kind: KindProbe, Label: c.Label}, s.sched.now)
			if err != nil {
				return nil, err
			}
			_ = created
		}
	}
	s.sched.now = target
	return executed, nil
}

// Rename moves a session under a caller-supplied stable id (used by the JSON
// harness so checks can address sessions by name).
func (e *Engine) Rename(oldID, newID string) bool {
	if newID == "" {
		return false
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	s, ok := e.sessions[oldID]
	if !ok {
		return false
	}
	if _, exists := e.sessions[newID]; exists {
		return false
	}
	delete(e.sessions, oldID)
	s.ID = newID
	e.sessions[newID] = s
	return true
}
