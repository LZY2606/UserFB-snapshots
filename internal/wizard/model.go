// Package wizard implements the resumable, compensating installation engine
// for the offline intranet desktop-app wizard.
//
// The engine performs every filesystem mutation inside one caller-designated
// root directory. It classifies plan entries (new file / overwrite / generated
// config), snapshots original bytes and permissions before overwriting,
// persists a recoverable journal after every completed step, and rolls back in
// reverse order on cancel or failure. Rollback never overwrites a target that
// another program modified after the install step: such cases are reported as
// conflicts and the external modification is preserved.
package wizard

import "time"

// PackageManifestSchema is the manifest format used by the demo package under
// package/. It is intentionally plain JSON + SHA-256 so the package is just a
// directory of materials plus a list; nothing is downloaded.
const PackageManifestSchema = "wizard-package/v1"

// JournalVersion is the on-disk journal format version.
const JournalVersion = 1

// StateDirName is the engine's private state directory inside the install
// root. It is never part of the install plan and rollback never removes it.
const StateDirName = ".wizard-state"

// Terminal / transient journal statuses.
const (
	StatusNew              = "new"
	StatusRunning          = "running"
	StatusRollingBack      = "rolling_back"
	StatusCompleted        = "completed"
	StatusCancelled        = "cancelled"         // user cancel, clean reverse rollback
	StatusRolledBack       = "rolled_back"       // a step failed, clean reverse rollback
	StatusRollbackConflict = "rollback_conflict" // rollback finished but kept conflicts
	StatusRollbackFailed   = "rollback_failed"
)

// Step statuses.
const (
	StepPending = "pending"
	StepRunning = "running"
	StepDone    = "done"
	StepFailed  = "failed"
	StepSkipped = "skipped" // a done step left untouched during resume
)

// Step kinds.
const (
	KindMkdir  = "mkdir"
	KindBackup = "backup"
	KindWrite  = "write"
	KindFault  = "fault"
	KindGate   = "gate"
)

// Plan entry categories shown in the browser plan view.
const (
	CatDir       = "dir"       // directory creation / existence
	CatNew       = "new"       // 新建文件
	CatOverwrite = "overwrite" // 覆盖旧文件
	CatConfig    = "config"    // 生成配置
)

// Conflict types.
const (
	ConflictExternalModified = "external-modified"
	ConflictDirNotEmpty      = "dir-not-empty"
	ConflictRollbackError    = "rollback-error"
)

// PackageFile is one entry in package/manifest.json.
type PackageFile struct {
	ID       string            `json:"id"`
	Path     string            `json:"path"`     // source file, relative to package directory
	Target   string            `json:"target"`   // install target, relative to the allowed root
	Mode     string            `json:"mode"`     // octal permission bits, e.g. "0755"
	Kind     string            `json:"kind"`     // "file" (default) or "config"
	SHA256   string            `json:"sha256"`   // SHA-256 of the source bytes
	Template bool              `json:"template"` // render {{KEY}} placeholders
	Values   map[string]string `json:"values"`   // template values
}

// PackageManifest is package/manifest.json.
type PackageManifest struct {
	Schema      string        `json:"schema"`
	Name        string        `json:"name"`
	DisplayName string        `json:"displayName"`
	Version     string        `json:"version"`
	Description string        `json:"description"`
	Dirs        []string      `json:"dirs"`
	Files       []PackageFile `json:"files"`
}

// Step is one recoverable action in the plan and journal.
//
// A package install expands each file entry into fine-grained steps
// (mkdir steps plus, for every existing target, an explicit backup step and
// then a write/generate step). The abstract action DSL in
// materials/cases.json uses the same primitive kinds (backup:<name>,
// write:<name>=<content>, fail, cancel).
type Step struct {
	ID       string `json:"id"`
	Seq      int    `json:"seq"`
	Kind     string `json:"kind"`
	Category string `json:"category,omitempty"`
	Label    string `json:"label,omitempty"`

	// Rel is the target path relative to the allowed root (mkdir/backup/write).
	Rel string `json:"rel,omitempty"`

	// Payload for write steps sourced from the package.
	SourceRel string            `json:"sourceRel,omitempty"`
	Template  bool              `json:"template,omitempty"`
	Values    map[string]string `json:"values,omitempty"`
	Mode      uint32            `json:"mode,omitempty"`

	// Inline payload for protocol/check scenarios (exactly one is used).
	ContentText string `json:"contentText,omitempty"`
	ContentB64  string `json:"contentB64,omitempty"`

	// Pairing between an explicit backup step and the write step it protects.
	BackupStepID string `json:"backupStepId,omitempty"`
	BackupFor    string `json:"backupFor,omitempty"`

	// Fault step / fault injection description.
	FaultMessage string `json:"faultMessage,omitempty"`

	// Gate step: blocks until the protocol/browser releases it (deterministic
	// cancel/crash tests and paced demos).
	GateName string `json:"gateName,omitempty"`

	// Facts captured while planning (read-only inspection).
	ExistsBefore bool   `json:"existsBefore,omitempty"`
	SizeBefore   int64  `json:"sizeBefore,omitempty"`
	HashBefore   string `json:"hashBefore,omitempty"`
	BackupBytes  int64  `json:"backupBytes,omitempty"`
	PlannedBytes int64  `json:"plannedBytes,omitempty"` // exact bytes the write step will produce

	// Runtime state persisted in the journal after every transition.
	Status     string      `json:"status"`
	Executions int         `json:"executions"`
	Attempts   int         `json:"attempts,omitempty"`
	StartedAt  *time.Time  `json:"startedAt,omitempty"`
	FinishedAt *time.Time  `json:"finishedAt,omitempty"`
	Result     *StepResult `json:"result,omitempty"`
	Error      string      `json:"error,omitempty"`
}

// StepResult records the facts needed for reverse compensation.
type StepResult struct {
	Path         string    `json:"path"`
	Rel          string    `json:"rel"`
	Existed      bool      `json:"existed"`
	CreatedDir   bool      `json:"createdDir,omitempty"`
	BytesWritten int64     `json:"bytesWritten,omitempty"`
	InstalledSHA string    `json:"installedSha256,omitempty"` // hash of bytes our step left at target
	OrigSHA      string    `json:"origSha256,omitempty"`      // hash of the pre-overwrite bytes
	OrigMode     uint32    `json:"origMode,omitempty"`
	OrigModTime  time.Time `json:"origModTime,omitempty"`
	RestoredSHA  string    `json:"restoredSha256,omitempty"`

	// Backup artifact used to restore this target.
	BackupFile    string `json:"backupFile,omitempty"`
	BackupMeta    string `json:"backupMeta,omitempty"`
	BackupStepID  string `json:"backupStepId,omitempty"`
	BackupCreated bool   `json:"backupCreated,omitempty"` // write step snapshotted inline

	// Compensation outcome.
	Compensated   bool   `json:"compensated,omitempty"`
	RestoreAction string `json:"restoreAction,omitempty"`
}

// Conflict describes a target whose current state cannot safely be reversed
// because something (another program) changed it after the install step.
type Conflict struct {
	Path        string    `json:"path"` // root-relative path
	AbsPath     string    `json:"absPath"`
	Type        string    `json:"type"`
	StepID      string    `json:"stepId,omitempty"`
	ExpectedSHA string    `json:"expectedSha256,omitempty"` // hash we installed
	CurrentSHA  string    `json:"currentSha256,omitempty"`  // hash observed during rollback
	Detail      string    `json:"detail"`
	At          time.Time `json:"at"`
}

// RollbackReport is the reverse-order compensation record.
type RollbackReport struct {
	Reason     string     `json:"reason"`
	StartedAt  time.Time  `json:"startedAt"`
	FinishedAt *time.Time `json:"finishedAt,omitempty"`
	Actions    []string   `json:"actions"`
	Restored   []string   `json:"restored"`
	Deleted    []string   `json:"deleted"`
	Kept       []Conflict `json:"kept"`
	Errors     []string   `json:"errors"`
}

// Journal is the recoverable per-step log at
// <root>/.wizard-state/journal.json. It is rewritten atomically after every
// step completion so a killed process leaves a consistent snapshot.
type Journal struct {
	Version         int             `json:"version"`
	SessionID       string          `json:"sessionId"`
	CreatedAt       time.Time       `json:"createdAt"`
	UpdatedAt       time.Time       `json:"updatedAt"`
	Root            string          `json:"root"`
	StateDir        string          `json:"stateDir"`
	PackageDir      string          `json:"packageDir,omitempty"`
	PackageName     string          `json:"packageName,omitempty"`
	PackageVersion  string          `json:"packageVersion,omitempty"`
	PlanDigest      string          `json:"planDigest,omitempty"`
	Status          string          `json:"status"`
	CancelRequested bool            `json:"cancelRequested,omitempty"`
	Steps           []*Step         `json:"steps"`
	Conflicts       []Conflict      `json:"conflicts"`
	Rollback        *RollbackReport `json:"rollback,omitempty"`
}

// DiskEstimate is the pre-install disk preview. Backups of overwritten files
// are counted as additional peak usage.
type DiskEstimate struct {
	NewContentBytes int64 `json:"newContentBytes"` // final payload/config bytes to write
	BackupBytes     int64 `json:"backupBytes"`     // original bytes preserved for overwrites
	StateBytes      int64 `json:"stateBytes"`      // existing engine state
	LogHeadroom     int64 `json:"logHeadroom"`     // journal/event growth allowance
	PeakBytes       int64 `json:"peakBytes"`       // NewContent + Backup + State + Headroom
	FreeBytes       int64 `json:"freeBytes"`       // free bytes on root's filesystem; -1 if unknown
	Enough          bool  `json:"enough"`
}

// PlanGroups classifies the write-facing steps for the plan view.
type PlanGroups struct {
	New       []*Step `json:"new"`
	Overwrite []*Step `json:"overwrite"`
	Config    []*Step `json:"config"`
	Dirs      []*Step `json:"dirs"`
}

// Plan is the full executable plan plus preview numbers.
type Plan struct {
	Root    string           `json:"root"`
	Package *PackageManifest `json:"package,omitempty"`
	Steps   []*Step          `json:"steps"`
	Groups  PlanGroups       `json:"groups"`
	Disk    DiskEstimate     `json:"disk"`
	BuiltAt time.Time        `json:"builtAt"`
}

// Fault selects a controllable failure point.
//
// StepID empty means no fault. Kind "error" fails that step (simulated write
// error) before/around its action; Kind "crash" runs the step, journals it,
// and then terminates the process abruptly to simulate an interruption.
type Fault struct {
	StepID  string `json:"stepId,omitempty"`
	Kind    string `json:"kind,omitempty"`
	Message string `json:"message,omitempty"`
}

// RunOptions controls one execution/resume pass.
type RunOptions struct {
	Resume  bool          `json:"resume,omitempty"`
	Fault   *Fault        `json:"fault,omitempty"`
	Delay   time.Duration `json:"-"` // per-step pacing for the browser demo
	DelayMS int64         `json:"delayMs,omitempty"`
}

// Event is a streamed progress/audit event (SSE, stdio protocol, Go sinks).
type Event struct {
	Type     string          `json:"type"`
	Time     time.Time       `json:"time"`
	StepID   string          `json:"stepId,omitempty"`
	Seq      int             `json:"seq,omitempty"`
	Step     *Step           `json:"step,omitempty"`
	Message  string          `json:"message,omitempty"`
	Status   string          `json:"status,omitempty"`
	Conflict *Conflict       `json:"conflict,omitempty"`
	Report   *RollbackReport `json:"report,omitempty"`
	Journal  *Journal        `json:"journal,omitempty"`
}

// EventSink receives engine events. Implementations must not retain the
// passed Step/Journal pointers after the call; the engine passes clones.
type EventSink func(Event)

// JournalSummary is the compact recovery view returned to the UI/checks.
type JournalSummary struct {
	SessionID      string    `json:"sessionId"`
	Status         string    `json:"status"`
	Root           string    `json:"root"`
	PackageName    string    `json:"packageName,omitempty"`
	PackageVersion string    `json:"packageVersion,omitempty"`
	TotalSteps     int       `json:"totalSteps"`
	DoneIDs        []string  `json:"doneIds"`
	PendingIDs     []string  `json:"pendingIds"`
	FailedIDs      []string  `json:"failedIds"`
	ConflictCount  int       `json:"conflictCount"`
	Recoverable    bool      `json:"recoverable"` // process died mid-run (status running)
	HasRollback    bool      `json:"hasRollback"`
	UpdatedAt      time.Time `json:"updatedAt"`
}
