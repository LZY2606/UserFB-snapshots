package app

import "time"

// Lifecycle states for an export task. A task moves through collection,
// packaging and publication; "completed" is only reachable after the atomic
// rename that publishes the package.
const (
	StateCollecting  = "collecting"
	StatePacking     = "packing"
	StatePublishing  = "publishing"
	StatePaused      = "paused"
	StateCompleted   = "completed"
	StateCanceled    = "canceled"
	StateCanceling   = "canceling"
	StateInterrupted = "interrupted"
	StateFailed      = "failed"
)

// Phase states shown by the UI.
const (
	PhasePending     = "pending"
	PhaseRunning     = "running"
	PhasePaused      = "paused"
	PhaseDone        = "done"
	PhaseCanceled    = "canceled"
	PhaseInterrupted = "interrupted"
	PhaseFailed      = "failed"
)

const (
	PhaseCollect = "collect"
	PhasePack    = "pack"
	PhasePublish = "publish"
)

// Deterministic checkpoints. Pausing is requested when the task is created,
// so demonstrations never depend on hitting a timing window.
const (
	PauseAfterCollect = "after-collect"
	PauseAfterPack    = "after-pack"
	PauseBeforeRename = "before-rename"
)

var validPausePoints = map[string]bool{
	PauseAfterCollect: true,
	PauseAfterPack:    true,
	PauseBeforeRename: true,
}

type Page struct {
	ID          string   `json:"id"`
	Title       string   `json:"title"`
	Body        string   `json:"body"`
	Refs        []string `json:"refs"`
	Attachments []string `json:"attachments"`
}

type Attachment struct {
	ID          string `json:"id"`
	Name        string `json:"name"`
	ContentType string `json:"contentType"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
}

type Document struct {
	ID          string       `json:"id"`
	Name        string       `json:"name"`
	Revision    int          `json:"revision"`
	CreatedAt   time.Time    `json:"createdAt"`
	UpdatedAt   time.Time    `json:"updatedAt"`
	Pages       []Page       `json:"pages"`
	Attachments []Attachment `json:"attachments"`
}

type DocumentSummary struct {
	ID              string    `json:"id"`
	Name            string    `json:"name"`
	Revision        int       `json:"revision"`
	UpdatedAt       time.Time `json:"updatedAt"`
	PageCount       int       `json:"pageCount"`
	AttachmentCount int       `json:"attachmentCount"`
}

type PhaseView struct {
	State      string     `json:"state"`
	StartedAt  *time.Time `json:"startedAt,omitempty"`
	FinishedAt *time.Time `json:"finishedAt,omitempty"`
	// Detail is a human-readable note, e.g. the deterministic checkpoint a
	// paused phase is waiting on.
	Detail string `json:"detail,omitempty"`
}

// TaskMeta is the durable part of a task. It is written atomically to
// data/tasks/<id>.json after every meaningful transition.
type TaskMeta struct {
	ID               string                `json:"id"`
	Name             string                `json:"name"`
	DocumentID       string                `json:"documentId"`
	DocumentName     string                `json:"documentName"`
	DocumentRevision int                   `json:"documentRevision"`
	CreatedAt        time.Time             `json:"createdAt"`
	UpdatedAt        time.Time             `json:"updatedAt"`
	State            string                `json:"state"`
	CurrentPhase     string                `json:"currentPhase,omitempty"`
	PausedAt         string                `json:"pausedAt,omitempty"`
	PauseAt          []string              `json:"pauseAt,omitempty"`
	Phases           map[string]*PhaseView `json:"phases"`
	Committed        bool                  `json:"committed"`
	CancelRequested  bool                  `json:"cancelRequested,omitempty"`
	DownloadName     string                `json:"downloadName"`
	DownloadURL      string                `json:"downloadUrl"`
	SnapshotDigest   string                `json:"snapshotDigest,omitempty"`
	Error            string                `json:"error,omitempty"`
	CanceledAt       *time.Time            `json:"canceledAt,omitempty"`
	InterruptedAt    *time.Time            `json:"interruptedAt,omitempty"`
	CompletedAt      *time.Time            `json:"completedAt,omitempty"`
}

type TaskView struct {
	TaskMeta
	DownloadAvailable bool `json:"downloadAvailable"`
}

// SnapshotManifest is produced synchronously when a task is created, while
// the document is locked. Its files are private copies and are never read
// from the live document again.
type SnapshotManifest struct {
	Format           string               `json:"format"`
	TaskID           string               `json:"taskId"`
	DocumentID       string               `json:"documentId"`
	DocumentName     string               `json:"documentName"`
	DocumentRevision int                  `json:"documentRevision"`
	CreatedAt        time.Time            `json:"createdAt"`
	Pages            []SnapshotPage       `json:"pages"`
	Attachments      []SnapshotAttachment `json:"attachments"`
}

type SnapshotPage struct {
	ID          string   `json:"id"`
	Title       string   `json:"title"`
	BodyPath    string   `json:"bodyPath"`
	BodySHA256  string   `json:"bodySha256"`
	Refs        []string `json:"refs"`
	Attachments []string `json:"attachments"`
}

type SnapshotAttachment struct {
	ID          string `json:"id"`
	Name        string `json:"name"`
	ContentType string `json:"contentType"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
	Path        string `json:"path"`
}

// PublicationManifest is the manifest.json at the root of the standard ZIP.
type PublicationManifest struct {
	Format           string                  `json:"format"`
	TaskID           string                  `json:"taskId"`
	ExportName       string                  `json:"exportName"`
	DocumentID       string                  `json:"documentId"`
	DocumentName     string                  `json:"documentName"`
	DocumentRevision int                     `json:"documentRevision"`
	CreatedAt        time.Time               `json:"createdAt"`
	Pages            []PublicationPage       `json:"pages"`
	Attachments      []PublicationAttachment `json:"attachments"`
}

type PublicationPage struct {
	ID          string   `json:"id"`
	Title       string   `json:"title"`
	Path        string   `json:"path"`
	SHA256      string   `json:"sha256"`
	Refs        []string `json:"refs"`
	Attachments []string `json:"attachments"`
}

type PublicationAttachment struct {
	// Present is false when a page references an attachment that was not part
	// of the frozen snapshot; the reference stays visible but no bytes exist.
	Present     bool   `json:"present"`
	ID          string `json:"id"`
	Name        string `json:"name"`
	ContentType string `json:"contentType"`
	Size        int64  `json:"size"`
	SHA256      string `json:"sha256"`
	Path        string `json:"path"`
}
