package wiz

import (
	"bufio"
	"encoding/json"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Journal is an append-only, fsynced JSONL recoverable log. Every completed
// step is persisted before the engine moves on, so a process killed at any
// point can be reconstructed by replaying the file.
type Journal struct {
	mu   sync.Mutex
	path string
	f    *os.File
	seq  int64
}

// OpenJournal opens (or creates) the journal in append mode and continues the
// sequence numbering from the existing records.
func OpenJournal(path string) (*Journal, error) {
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_RDWR|os.O_APPEND, 0o644)
	if err != nil {
		return nil, err
	}
	j := &Journal{path: path, f: f}
	events, err := ReadJournal(path)
	if err != nil {
		f.Close()
		return nil, err
	}
	if len(events) > 0 {
		j.seq = events[len(events)-1].Seq
	}
	return j, nil
}

// Append writes one event and fsyncs it.
func (j *Journal) Append(runID, typ, stepID string, data any) (Event, error) {
	j.mu.Lock()
	defer j.mu.Unlock()
	j.seq++
	ev := Event{
		Seq:    j.seq,
		Time:   time.Now().Format(time.RFC3339Nano),
		RunID:  runID,
		Type:   typ,
		StepID: stepID,
	}
	if data != nil {
		raw, err := json.Marshal(data)
		if err != nil {
			return Event{}, err
		}
		ev.Data = raw
	}
	line, err := json.Marshal(ev)
	if err != nil {
		return Event{}, err
	}
	line = append(line, '\n')
	if _, err := j.f.Write(line); err != nil {
		return Event{}, err
	}
	if err := j.f.Sync(); err != nil {
		return Event{}, err
	}
	return ev, nil
}

// Close closes the underlying file.
func (j *Journal) Close() error {
	j.mu.Lock()
	defer j.mu.Unlock()
	if j.f != nil {
		return j.f.Close()
	}
	return nil
}

// Path returns the journal file path.
func (j *Journal) Path() string { return j.path }

// Seq returns the last assigned sequence number.
func (j *Journal) Seq() int64 {
	j.mu.Lock()
	defer j.mu.Unlock()
	return j.seq
}

// ReadJournal reads all events from a JSONL file. Corrupt trailing lines are
// ignored only if they cannot be parsed (a torn write from a crash).
func ReadJournal(path string) ([]Event, error) {
	f, err := os.Open(path)
	if err != nil {
		if os.IsNotExist(err) {
			return nil, nil
		}
		return nil, err
	}
	defer f.Close()
	var events []Event
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 0, 64*1024), 16*1024*1024)
	for sc.Scan() {
		line := sc.Bytes()
		if len(line) == 0 {
			continue
		}
		var ev Event
		if err := json.Unmarshal(line, &ev); err != nil {
			// Torn/corrupt tail: stop replay at the last durable record.
			break
		}
		events = append(events, ev)
	}
	if err := sc.Err(); err != nil {
		return events, err
	}
	return events, nil
}

// RecoveredRun is the result of replaying the latest run in a journal.
type RecoveredRun struct {
	RunID          string
	Plan           *Plan
	Steps          []*Action
	Conflicts      []Conflict
	CancelRequested bool
	Terminal       bool
	Status         RunStatus
	LastSeq        int64
}

// ReplayLastRun reconstructs the most recent run found in events.
func ReplayLastRun(events []Event) *RecoveredRun {
	var runID string
	planIdx := -1
	for i := len(events) - 1; i >= 0; i-- {
		if events[i].Type == EvPlan {
			runID = events[i].RunID
			planIdx = i
			break
		}
	}
	if runID == "" {
		return nil
	}
	rec := &RecoveredRun{RunID: runID, Status: RunInterrupted}
	var plan Plan
	if planIdx >= 0 && len(events[planIdx].Data) > 0 {
		if err := json.Unmarshal(events[planIdx].Data, &plan); err == nil {
			rec.Plan = &plan
		}
	}
	if rec.Plan == nil {
		rec.Plan = &Plan{ID: runID}
	}
	// Index steps by id for merging step-done records.
	byID := map[string]*Action{}
	for _, st := range rec.Plan.Steps {
		byID[st.ID] = st
	}
	for _, ev := range events {
		if ev.RunID != runID {
			continue
		}
		if ev.Seq > rec.LastSeq {
			rec.LastSeq = ev.Seq
		}
		switch ev.Type {
		case EvStepStart:
			if st := byID[ev.StepID]; st != nil && st.Status == StatusPending {
				st.Status = StatusRunning
			}
		case EvStepDone:
			var st Action
			if len(ev.Data) > 0 && json.Unmarshal(ev.Data, &st) == nil {
				st.Replayed = true
				st.Status = StatusDone
				if old := byID[ev.StepID]; old != nil {
					st.Seq = old.Seq
					if st.Title == "" {
						st.Title = old.Title
					}
				}
				rec.Plan.Steps = mergeStep(rec.Plan.Steps, &st)
				if idx := findStepIdx(rec.Plan.Steps, ev.StepID); idx >= 0 {
					byID[ev.StepID] = rec.Plan.Steps[idx]
				}
			} else if st := byID[ev.StepID]; st != nil {
				st.Status = StatusDone
				st.Replayed = true
			}
		case EvStepFailed:
			if st := byID[ev.StepID]; st != nil {
				st.Status = StatusFailed
			}
		case EvCancel:
			rec.CancelRequested = true
		case EvConflict:
			var c Conflict
			if len(ev.Data) > 0 && json.Unmarshal(ev.Data, &c) == nil {
				rec.Conflicts = append(rec.Conflicts, c)
			}
		case EvTerminal:
			rec.Terminal = true
			var meta struct {
				Status RunStatus `json:"status"`
			}
			if len(ev.Data) > 0 && json.Unmarshal(ev.Data, &meta) == nil && meta.Status != "" {
				rec.Status = meta.Status
			} else {
				rec.Status = RunRolledBack
			}
		}
	}
	rec.Steps = rec.Plan.Steps
	if rec.Terminal {
		if rec.Status == RunInterrupted {
			rec.Status = RunCompleted
		}
	} else {
		rec.Status = RunInterrupted
	}
	return rec
}

func findStepIdx(steps []*Action, id string) int {
	for i, st := range steps {
		if st != nil && st.ID == id {
			return i
		}
	}
	return -1
}

// mergeStep replaces the step with the same id or appends it.
func mergeStep(steps []*Action, in *Action) []*Action {
	for i, st := range steps {
		if st != nil && st.ID == in.ID {
			steps[i] = in
			return steps
		}
	}
	return append(steps, in)
}
