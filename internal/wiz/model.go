// Package wiz implements the recoverable install engine for the offline
// intranet desktop-app demo wizard.
//
// All file mutations are confined to a single designated root directory
// (Layout.Root). The package source (materials/manifest.json + payload
// files) is only ever read and hash-verified; nothing is downloaded.
package wiz

import (
	"encoding/json"
	"sync"
	"time"
)

// StepKind classifies what a plan step does on disk.
type StepKind string

const (
	// KindMkdir creates a directory that did not exist before.
	KindMkdir StepKind = "mkdir"
	// KindBackup is an explicit backup action (the abstract "backup:cfg").
	KindBackup StepKind = "backup"
	// KindOverwrite replaces an existing file; original bytes + mode are backed up.
	KindOverwrite StepKind = "overwrite"
	// KindWriteNew creates a file that did not exist before.
	KindWriteNew StepKind = "write-new"
	// KindConfig generates a configuration file from install parameters.
	KindConfig StepKind = "config"
	// KindFailPoint is a controllable injected failure with no filesystem effect.
	KindFailPoint StepKind = "failpoint"
)

// StepStatus is the per-step lifecycle state.
type StepStatus string

const (
	StatusPending     StepStatus = "pending"
	StatusRunning     StepStatus = "running"
	StatusDone        StepStatus = "done"
	StatusFailed      StepStatus = "failed"
	StatusRolledBack  StepStatus = "rolledback"
	StatusConflict    StepStatus = "conflict"
	StatusSkipped     StepStatus = "skipped"
	StatusInterrupted StepStatus = "interrupted"
)

// RunStatus is the lifecycle state of one install run.
type RunStatus string

const (
	RunIdle              RunStatus = "idle"
	RunRunning           RunStatus = "running"
	RunCompleted         RunStatus = "completed"
	RunRolledBack        RunStatus = "rolled-back"
	RunRollbackConflict  RunStatus = "rollback-conflict"
	RunInterrupted       RunStatus = "interrupted"
)

// Event types persisted to the append-only recoverable journal.
const (
	EvRunStart       = "run-start"
	EvPlan           = "plan"
	EvStepStart      = "step-start"
	EvStepDone       = "step-done"
	EvStepFailed     = "step-failed"
	EvCancel         = "cancel-requested"
	EvExternalModify = "external-modify"
	EvRollbackStart  = "rollback-start"
	EvStepRollback   = "step-rollback"
	EvConflict       = "conflict"
	EvResume         = "resume"
	EvResumeSkip      = "resume-skip"
	EvTerminal       = "run-terminal"
	EvEngineRestart  = "engine-restart"
)

// Action is one planned install step and its runtime record.
type Action struct {
	ID      string    `json:"id"`
	Seq     int       `json:"seq"`
	Kind    StepKind  `json:"kind"`
	Title   string    `json:"title"`
	RelPath string    `json:"relPath,omitempty"` // path relative to the install target dir
	Content []byte    `json:"content,omitempty"` // desired bytes for write/config steps
	Mode    uint32    `json:"mode,omitempty"`   // desired permission bits for new files

	// Runtime / journal-recorded fields.
	Status       StepStatus `json:"status"`
	Message      string     `json:"message,omitempty"`
	PreExists    bool       `json:"preExists,omitempty"`    // target existed before this step
	Created      bool       `json:"created,omitempty"`       // this run created the path
	PreMode      uint32     `json:"preMode,omitempty"`       // original permission bits
	PreSize      int64      `json:"preSize,omitempty"`
	PreSHA       string     `json:"preSha256,omitempty"`     // sha256 of original bytes
	InstalledSHA string     `json:"installedSha256,omitempty"` // sha256 of bytes the installer wrote
	BackupRel    string     `json:"backupRel,omitempty"`    // backup file relative to state dir
	BackupMeta   string     `json:"backupMetaRel,omitempty"` // backup metadata relative to state dir
	Rollback     string     `json:"rollback,omitempty"`      // restored|removed|kept-conflict|skipped-preexisting|backup-removed
	Replayed     bool       `json:"replayed,omitempty"`      // reconstructed from journal after restart
	Fault        *Fault     `json:"fault,omitempty"`
	Conflict     *Conflict  `json:"conflict,omitempty"`
}

// Fault is a controllable failure injection attached to a step.
type Fault struct {
	StepID string `json:"stepId"`
	When   string `json:"when"` // currently only "before"
	Code   string `json:"code,omitempty"`
}

// Conflict describes a rollback conflict caused by an external modification.
type Conflict struct {
	Path        string `json:"path"`
	StepID      string `json:"stepId"`
	Reason      string `json:"reason"`
	Detail      string `json:"detail"`
	BackupSHA   string `json:"backupSha256,omitempty"`
	InstalledSHA string `json:"installedSha256,omitempty"`
	CurrentSHA  string `json:"currentSha256"`
	CurrentSize int64  `json:"currentSize"`
	Preserved   bool   `json:"preserved"` // true: the external modification was kept on disk
	At          string `json:"at"`
}

// Plan is the ordered list of actions for one run.
type Plan struct {
	ID        string     `json:"id"`
	Mode      string     `json:"mode"` // "package" | "scenario"
	Scenario  string     `json:"scenario,omitempty"`
	Title     string     `json:"title"`
	CreatedAt time.Time  `json:"createdAt"`
	Steps     []*Action  `json:"steps"`
}

// Run is one execution of a plan. It is safe for concurrent snapshot use via mu.
type Run struct {
	mu *sync.RWMutex `json:"-"`

	ID             string      `json:"id"`
	Mode           string      `json:"mode"`
	Scenario       string      `json:"scenario,omitempty"`
	Status         RunStatus   `json:"status"`
	Reason         string      `json:"reason,omitempty"`
	Plan           *Plan       `json:"plan"`
	Conflicts      []Conflict  `json:"conflicts"`
	StartedAt      time.Time   `json:"startedAt"`
	FinishedAt     *time.Time  `json:"finishedAt,omitempty"`
	Faults         []Fault     `json:"faults,omitempty"`
	CrashAfter     string      `json:"crashAfterStep,omitempty"`
	InterruptAfter string      `json:"interruptAfterStep,omitempty"`
	Replayed       bool        `json:"replayed,omitempty"`

	cancelCh   chan struct{}  `json:"-"`
	cancelOnce *sync.Once     `json:"-"`
}

// NewRun creates a run with a cancellable channel.
func NewRun(id, mode, scenario string, plan *Plan) *Run {
	return &Run{
		ID:         id,
		Mode:       mode,
		Scenario:   scenario,
		Status:     RunRunning,
		Plan:       plan,
		StartedAt:  time.Now(),
		mu:         &sync.RWMutex{},
		cancelCh:   make(chan struct{}),
		cancelOnce: &sync.Once{},
	}
}

// Cancel signals cooperative cancellation.
func (r *Run) Cancel() {
	r.cancelOnce.Do(func() { close(r.cancelCh) })
}

// Canceled reports whether cancellation was requested.
func (r *Run) Canceled() bool {
	select {
	case <-r.cancelCh:
		return true
	default:
		return false
	}
}

// CancelCh exposes the cancellation channel for interruptible sleeps.
func (r *Run) CancelCh() <-chan struct{} { return r.cancelCh }

// SetStatus updates the run status under the run lock.
func (r *Run) SetStatus(s RunStatus, reason string) {
	r.mu.Lock()
	r.Status = s
	if reason != "" {
		r.Reason = reason
	}
	if s == RunCompleted || s == RunRolledBack || s == RunRollbackConflict {
		t := time.Now()
		r.FinishedAt = &t
	}
	r.mu.Unlock()
}

// StatusNow returns the current run status safely.
func (r *Run) StatusNow() RunStatus {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.Status
}

// AddConflict records a rollback conflict.
func (r *Run) AddConflict(c Conflict) {
	r.mu.Lock()
	r.Conflicts = append(r.Conflicts, c)
	r.mu.Unlock()
}

// Snapshot returns a deep-enough copy safe to marshal while execution continues.
func (r *Run) Snapshot() *Run {
	if r == nil {
		return nil
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	cp := *r
	cp.Conflicts = make([]Conflict, len(r.Conflicts))
	copy(cp.Conflicts, r.Conflicts)
	if r.Plan != nil {
		p := *r.Plan
		p.Steps = make([]*Action, len(r.Plan.Steps))
		for i, st := range r.Plan.Steps {
			if st == nil {
				continue
			}
			a := *st
			if st.Conflict != nil {
				c := *st.Conflict
				a.Conflict = &c
			}
			if st.Fault != nil {
				f := *st.Fault
				a.Fault = &f
			}
			p.Steps[i] = &a
		}
		cp.Plan = &p
	}
	return &cp
}

// Event is one journal record (one JSON object per line).
type Event struct {
	Seq    int64           `json:"seq"`
	Time   string          `json:"time"`
	RunID  string          `json:"runId"`
	Type   string          `json:"type"`
	StepID string          `json:"stepId,omitempty"`
	Data   json.RawMessage `json:"data,omitempty"`
}

// StartRequest is accepted by the HTTP API and the stdio CLI.
type StartRequest struct {
	Mode               string `json:"mode"` // "package" (default) or "scenario"
	Scenario           string `json:"scenario"`
	Seed               bool   `json:"seed"` // seed canonical scenario/package state before planning
	FailStepID         string `json:"failStepId,omitempty"`
	CrashAfterStep     string `json:"crashAfterStep,omitempty"`
	InterruptAfterStep string `json:"interruptAfterStep,omitempty"`
}

// ResumeRequest asks the engine to continue or compensate a recovered run.
type ResumeRequest struct {
	Action string `json:"action"` // "continue" (default) | "rollback"
}

// ExternalModifyRequest simulates another program writing a target file.
type ExternalModifyRequest struct {
	RelPath string `json:"relPath"`
	StepID  string `json:"stepId,omitempty"`
	Content string `json:"content"`
}

// ResetRequest resets the designated root and optionally seeds a demo state.
type ResetRequest struct {
	Seed string `json:"seed"` // "" | "empty" | "package" | "normal" | "counterexample" | "recovery"
}

// FileSide is one side of the comparison view.
type FileSide struct {
	Exists bool   `json:"exists"`
	Text   string `json:"text,omitempty"`
	SHA256 string `json:"sha256,omitempty"`
	Size   int64  `json:"size,omitempty"`
	Mode   string `json:"mode,omitempty"`
	Truncated bool `json:"truncated,omitempty"`
}

// CompareView is the file comparison data for one step.
type CompareView struct {
	RunID     string     `json:"runId"`
	Step      *Action    `json:"step"`
	Backup    *FileSide  `json:"backup,omitempty"`
	Installed *FileSide  `json:"installed,omitempty"`
	Current   *FileSide  `json:"current,omitempty"`
	Conflict  *Conflict  `json:"conflict,omitempty"`
}

// StateDTO is the full snapshot consumed by the browser and CLI clients.
type StateDTO struct {
	Root       string      `json:"root"`
	Target     string      `json:"target"`
	StateDir   string      `json:"stateDir"`
	Package    *PackageDTO `json:"package,omitempty"`
	Current    *Run        `json:"current,omitempty"`
	Recovered  *Run        `json:"recovered,omitempty"`
	JournalSeq int64       `json:"journalSeq"`
	Time       string      `json:"time"`
}
