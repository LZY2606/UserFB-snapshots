// Package notebook implements the computation engine behind the notebook UI.
// Cells are identified by stable IDs and expressions reference other cells by
// ID, never by display name or position.
package notebook

import "time"

// Status values shown by the UI.
const (
	StatusIdle    = "idle"    // never computed (未运行)
	StatusRunning = "running" // a current-version run is executing (运行中)
	StatusLatest  = "latest"  // output matches current expression and deps (最新)
	StatusStale   = "stale"   // output is out of date (过期)
	StatusFailed  = "failed"  // the current output failed (失败)
)

// Output is the result currently displayed for a cell. Not every stale cell
// has a value: a run that was superseded can leave a stale marker behind.
type Output struct {
	Status      string           `json:"status"`
	Value       *int64           `json:"value,omitempty"`
	Error       string           `json:"error,omitempty"`
	Version     int64            `json:"version"`
	DepVersions map[string]int64 `json:"depVersions,omitempty"`
	Key         string           `json:"key,omitempty"`
	Reason      string           `json:"reason,omitempty"`
}

// HistoryEntry records a completed, cancelled, or superseded computation.
// History survives save/reopen even though live execution state does not.
type HistoryEntry struct {
	RunID       string           `json:"runId"`
	Status      string           `json:"status"` // success, failed, cancelled, superseded
	Value       *int64           `json:"value,omitempty"`
	Error       string           `json:"error,omitempty"`
	Version     int64            `json:"version"`
	DepVersions map[string]int64 `json:"depVersions,omitempty"`
	At          time.Time        `json:"at"`
	Note        string           `json:"note,omitempty"`
	Runs        string           `json:"runs,omitempty"`
}

// Cell is a unit of the notebook. ID is stable; Name is only a display label.
type Cell struct {
	ID      string         `json:"id"`
	Name    string         `json:"name"`
	Expr    string         `json:"expr"`
	Delay   string         `json:"delay"`
	Version int64          `json:"version"`
	Output  *Output        `json:"output,omitempty"`
	History []HistoryEntry `json:"history,omitempty"`
}

// Task is a shared computation node. Tasks are shared by key, where the key
// captures the cell version and every transitive dependency version. A task
// keeps a user set so cancelling one consumer does not cancel a computation
// another consumer still needs.
type Task struct {
	Key         string            `json:"key"`
	CellID      string            `json:"cellId"`
	Version     int64             `json:"version"`
	Expr        string            `json:"expr"`
	Bucket      string            `json:"bucket"`
	State       string            `json:"state"` // waiting, ready, delivered, cancelled
	Users       map[string]bool   `json:"users"`
	DepKeys     map[string]string `json:"depKeys"`               // id -> key
	DepVersions map[string]int64  `json:"depVersions,omitempty"` // transitive closure
	Value       *int64            `json:"value,omitempty"`
	Error       string            `json:"error,omitempty"`
}

// Run is one explicit request to compute a cell. It is bound to the versions
// of the cell's whole dependency closure at request time.
type Run struct {
	// DepVersions is a convenience copy of Snapshot used when rendering the
	// request; the engine always reads Snapshot directly.
	ID            string            `json:"id"`
	Target        string            `json:"target"`
	TargetVersion int64             `json:"targetVersion"`
	Snapshot      map[string]int64  `json:"snapshot"`
	Closure       []string          `json:"closure"`
	TaskKeys      map[string]string `json:"taskKeys"`
	Active        bool              `json:"active"`
	Obsolete      bool              `json:"obsolete"`
	Cancelled     bool              `json:"cancelled"`
	Outcome       string            `json:"outcome,omitempty"`
	CreatedAt     time.Time         `json:"createdAt"`
}

// RunError describes a request rejected before any computation was scheduled.
type RunError struct {
	Kind    string   `json:"kind"` // cycle, parse, missing, notfound
	CellID  string   `json:"cellId,omitempty"`
	Message string   `json:"message"`
	Cycle   []string `json:"cycle,omitempty"`
}

func (e *RunError) Error() string { return e.Message }

// Views are API representations.

type CellView struct {
	ID      string         `json:"id"`
	Name    string         `json:"name"`
	Expr    string         `json:"expr"`
	Delay   string         `json:"delay"`
	Version int64          `json:"version"`
	Status  string         `json:"status"`
	Output  *Output        `json:"output,omitempty"`
	History []HistoryEntry `json:"history,omitempty"`
}

type TaskView struct {
	Key         string            `json:"key"`
	CellID      string            `json:"cellId"`
	Version     int64             `json:"version"`
	Bucket      string            `json:"bucket"`
	State       string            `json:"state"`
	UserRuns    []string          `json:"userRuns"`
	Value       *int64            `json:"value,omitempty"`
	Error       string            `json:"error,omitempty"`
	DepVersions map[string]int64  `json:"depVersions,omitempty"`
	DepKeys     map[string]string `json:"depKeys,omitempty"`
}

type BucketView struct {
	Bucket  string   `json:"bucket"`
	Ready   int      `json:"ready"`
	Waiting int      `json:"waiting"`
	Tasks   []string `json:"tasks"`
}

type RunView struct {
	ID            string           `json:"id"`
	Target        string           `json:"target"`
	TargetVersion int64            `json:"targetVersion"`
	Snapshot      map[string]int64 `json:"snapshot"`
	Closure       []string         `json:"closure"`
	Active        bool             `json:"active"`
	Obsolete      bool             `json:"obsolete"`
	Cancelled     bool             `json:"cancelled"`
	// Outcome summarises a finished request: "success", "failed",
	// "superseded" (its replies arrived after its inputs changed) or
	// "cancelled". Empty while the request is still pending.
	Outcome string `json:"outcome,omitempty"`
}

type StateView struct {
	Revision int64        `json:"revision"`
	Order    []string     `json:"order"`
	Cells    []CellView   `json:"cells"`
	Runs     []RunView    `json:"runs"`
	Tasks    []TaskView   `json:"tasks"`
	Buckets  []BucketView `json:"buckets"`
}

// RunResult is returned by Run. On success Cycle is nil. A cycle or any other
// pre-execution error is returned as *RunError instead, with no tasks created.
type RunResult struct {
	RunID    string           `json:"runId"`
	Target   string           `json:"target"`
	Closure  []string         `json:"closure"`
	Snapshot map[string]int64 `json:"snapshot"`
	Status   StateView        `json:"state"`
}

type ReleaseResult struct {
	Bucket   string    `json:"bucket"`
	Released []string  `json:"released"`
	State    StateView `json:"state"`
}

type CancelResult struct {
	RunID     string    `json:"runId,omitempty"`
	Cancelled bool      `json:"cancelled"`
	Message   string    `json:"message"`
	State     StateView `json:"state"`
}
