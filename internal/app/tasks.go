package app

import (
	"archive/zip"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

var ErrConflict = errors.New("task is committed")

// Manager coordinates the task state machine. All state transitions are
// made under m.mu; the slow parts (copying, zipping) run without it, but the
// commit (atomic rename) is performed while holding m.mu so that Cancel either
// wins cleanly before the rename or observes a completed task after it.
type Manager struct {
	store   *Store
	dataDir string
	mu      sync.Mutex // guards handles, handle flags and task state transitions
	handles map[string]*taskHandle
}

type taskHandle struct {
	cond      *sync.Cond // guarded by Manager.mu
	cancelReq bool
	dead      bool // Manager.Close started: simulate process exit, write no state
	resumed   bool // a manual pause was released by Resume
	ctx       context.Context
	cancel    context.CancelFunc
	done      chan struct{}
}

// Close stops the in-process pipelines without recording new task states,
// emulating a process exit. On the next NewServer/Recover call, interrupted
// tasks are marked and cleaned, and published files stay downloadable.
func (m *Manager) Close() {
	m.mu.Lock()
	handles := make([]*taskHandle, 0, len(m.handles))
	for id, h := range m.handles {
		h.dead = true
		h.cancelReq = true
		h.cancel()
		h.cond.Broadcast()
		handles = append(handles, h)
		delete(m.handles, id)
	}
	m.mu.Unlock()
	for _, h := range handles {
		select {
		case <-h.done:
		case <-time.After(5 * time.Second):
		}
	}
}

func NewManager(store *Store, dataDir string) *Manager {
	m := &Manager{store: store, dataDir: dataDir, handles: map[string]*taskHandle{}}
	return m
}

func (m *Manager) Recover() error {
	tasks := m.store.ListTasks()
	for _, t := range tasks {
		download := m.store.ReservedPath("downloads", t.ID+".zip")
		st, statErr := os.Stat(download)
		hasPublished := statErr == nil && st.Size() > 0
		// The rename is the durable commit point: if the published file exists
		// (even if the crash happened before the task record was updated), the
		// task must resume as completed and the file must never be removed.
		if hasPublished && verifyZipFile(download) == nil && t.State != StateCanceled {
			if t.State != StateCompleted || !t.Committed {
				now := time.Now().UTC()
				t.State = StateCompleted
				t.Committed = true
				t.CompletedAt = &now
				t.CurrentPhase = ""
				t.PausedAt = ""
				t.DownloadName = downloadName(t)
				t.DownloadURL = "/downloads/" + t.ID + ".zip"
				if t.Phases == nil {
					t.Phases = newPhases()
				}
				for _, name := range []string{PhaseCollect, PhasePack, PhasePublish} {
					if p := t.Phases[name]; p != nil && p.State != PhaseDone {
						p.State = PhaseDone
						fin := now
						p.FinishedAt = &fin
					}
				}
				if err := m.store.SaveTask(t); err != nil {
					return err
				}
			}
			m.cleanupUnpublished(t.ID)
			continue
		}
		if t.State == StateCompleted || t.Committed {
			// Metadata claims a commit but the file is gone or unreadable.
			now := time.Now().UTC()
			t.State = StateInterrupted
			t.InterruptedAt = &now
			t.Error = "published file is missing or unreadable"
			t.UpdatedAt = now
			_ = m.store.SaveTask(t)
			m.cleanupUnpublished(t.ID)
			continue
		}
		if t.State == StateCanceled || t.State == StateInterrupted {
			m.cleanupUnpublished(t.ID)
			continue
		}
		if t.State == StateFailed {
			m.cleanupUnpublished(t.ID)
			continue
		}
		m.markInterrupted(&t)
		m.cleanupUnpublished(t.ID)
	}
	// Any stale staging/exporting directory is a temporary artifact of a task
	// that is no longer running.
	_ = os.RemoveAll(m.store.ReservedPath("exporting"))
	_ = os.MkdirAll(m.store.ReservedPath("exporting"), 0o755)
	entries, _ := os.ReadDir(m.store.ReservedPath("staging"))
	for _, e := range entries {
		_ = os.RemoveAll(m.store.ReservedPath("staging", e.Name()))
	}
	return nil
}

func (m *Manager) markInterrupted(t *TaskMeta) {
	now := time.Now().UTC()
	t.State = StateInterrupted
	t.InterruptedAt = &now
	t.UpdatedAt = now
	t.CancelRequested = false
	if t.Phases == nil {
		t.Phases = newPhases()
	}
	cur := t.CurrentPhase
	if p := t.Phases[cur]; cur != "" && p != nil && p.State != PhaseDone {
		p.State = PhaseInterrupted
		t.CurrentPhase = cur
	} else {
		// The task was paused/died at a phase boundary: mark the first phase
		// that never finished as interrupted.
		cur = ""
		for _, name := range []string{PhaseCollect, PhasePack, PhasePublish} {
			if p := t.Phases[name]; p != nil && p.State != PhaseDone {
				p.State = PhaseInterrupted
				cur = name
				break
			}
		}
		t.CurrentPhase = cur
	}
	_ = m.store.SaveTask(*t)
}

func (m *Manager) cleanupUnpublished(taskID string) {
	_ = os.RemoveAll(m.store.ReservedPath("snapshots", taskID))
	_ = os.RemoveAll(m.store.ReservedPath("exporting", taskID))
	_ = os.RemoveAll(m.store.ReservedPath("staging", taskID+".zip"))
	_ = os.RemoveAll(m.store.ReservedPath("staging", taskID+".zip.tmp"))
	matches, _ := filepath.Glob(m.store.ReservedPath("staging", taskID+"-*.zip.tmp"))
	for _, p := range matches {
		_ = os.RemoveAll(p)
	}
}

func newPhases() map[string]*PhaseView {
	return map[string]*PhaseView{
		PhaseCollect: {State: PhasePending},
		PhasePack:    {State: PhasePending},
		PhasePublish: {State: PhasePending},
	}
}

// stagedArtifact is a closed ZIP that has not been published. Its hash is
// checked immediately before the commit rename so a damaged temp file can
// never become a "completed" download.
type stagedArtifact struct {
	path string
	sha  string
	size int64
}

type CreateTaskRequest struct {
	DocumentID string   `json:"documentId"`
	Name       string   `json:"name"`
	PauseAt    []string `json:"pauseAt"`
}

func (m *Manager) CreateTask(req CreateTaskRequest) (TaskView, error) {
	for _, p := range req.PauseAt {
		if !validPausePoints[p] {
			return TaskView{}, fmt.Errorf("unknown pause point %q", p)
		}
	}
	if !validID(req.DocumentID) {
		return TaskView{}, ErrNotFound
	}
	id, err := m.store.NewTaskID()
	if err != nil {
		return TaskView{}, err
	}
	// SnapshotDocument holds the store write lock for the capture, so the
	// revision copied here cannot be interleaved with an edit.
	snapshot, doc, err := m.store.SnapshotDocument(id, req.DocumentID)
	if err != nil {
		return TaskView{}, err
	}
	name := strings.TrimSpace(req.Name)
	if name == "" {
		name = doc.Name
	}
	now := time.Now().UTC()
	t := TaskMeta{
		ID: id, Name: name, DocumentID: doc.ID, DocumentName: doc.Name,
		DocumentRevision: snapshot.DocumentRevision, CreatedAt: now, UpdatedAt: now,
		State: StateCollecting, CurrentPhase: PhaseCollect, PauseAt: req.PauseAt,
		Phases: newPhases(), DownloadName: "", DownloadURL: "/downloads/" + id + ".zip",
	}
	t.Phases[PhaseCollect].State = PhaseRunning
	t.Phases[PhaseCollect].StartedAt = &now
	raw, err := json.Marshal(snapshot)
	if err != nil {
		m.cleanupUnpublished(id)
		return TaskView{}, err
	}
	t.SnapshotDigest = digestBytes(raw)
	if err := m.store.RegisterTask(t); err != nil {
		m.cleanupUnpublished(id)
		return TaskView{}, err
	}
	m.mu.Lock()
	m.startLocked(t)
	// Build the initial view while still holding the lock: the pipeline
	// goroutine cannot mutate t until it acquires the same lock.
	v := m.view(t)
	m.mu.Unlock()
	return v, nil
}

func (m *Manager) startLocked(t TaskMeta) {
	ctx, cancel := context.WithCancel(context.Background())
	h := &taskHandle{cancel: cancel, ctx: ctx, done: make(chan struct{})}
	h.cond = sync.NewCond(&m.mu)
	m.handles[t.ID] = h
	go m.run(t, h)
}

// view builds a response snapshot. SaveTask is atomic (temp file + rename) and
// the phases map is copied so a view never shares mutable pointers with a
// running pipeline.
func (m *Manager) view(t TaskMeta) TaskView {
	_, err := os.Stat(m.store.ReservedPath("downloads", t.ID+".zip"))
	avail := err == nil && (t.Committed || t.State == StateCompleted)
	if avail {
		t.DownloadName = downloadName(t)
	}
	copyPhases(&t)
	return TaskView{TaskMeta: t, DownloadAvailable: avail}
}

func copyPhases(t *TaskMeta) {
	if t.Phases == nil {
		return
	}
	cp := make(map[string]*PhaseView, len(t.Phases))
	for k, v := range t.Phases {
		if v == nil {
			cp[k] = nil
			continue
		}
		c := *v
		cp[k] = &c
	}
	t.Phases = cp
}

func downloadName(t TaskMeta) string {
	base := safeName(t.Name)
	rev := t.DocumentRevision
	if rev < 1 {
		rev = 1
	}
	return fmt.Sprintf("%s-v%d-%s.zip", base, rev, t.ID)
}

func (m *Manager) GetTask(id string) (TaskView, error) {
	if !validID(id) {
		return TaskView{}, ErrNotFound
	}
	t, err := m.store.GetTask(id)
	if err != nil {
		return TaskView{}, err
	}
	return m.view(t), nil
}

func (m *Manager) ListTasks() []TaskView {
	tasks := m.store.ListTasks()
	out := make([]TaskView, 0, len(tasks))
	for _, t := range tasks {
		out = append(out, m.view(t))
	}
	return out
}

// Resume releases a manually paused checkpoint.
func (m *Manager) Resume(id string) (TaskView, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	t, err := m.store.GetTask(id)
	if err != nil {
		return TaskView{}, err
	}
	h := m.handles[id]
	if t.State != StatePaused || h == nil {
		return TaskView{}, ErrConflict
	}
	t.State = StateCollecting
	switch t.PausedAt {
	case PauseAfterCollect:
		t.State = StatePacking
		t.CurrentPhase = PhasePack
	case PauseAfterPack, PauseBeforeRename:
		t.State = StatePublishing
		t.CurrentPhase = PhasePublish
	}
	t.PausedAt = ""
	t.UpdatedAt = time.Now().UTC()
	if err := m.store.SaveTask(t); err != nil {
		return TaskView{}, err
	}
	h.resumed = true
	h.cond.Broadcast()
	return m.view(t), nil
}

// Cancel is the only destructive action. Before the atomic rename it stops the
// pipeline and removes all temporary artifacts. At or after the rename it is a
// no-op that reports the task as completed; the published file is never touched.
func (m *Manager) Cancel(id string) (TaskView, error) {
	if !validID(id) {
		return TaskView{}, ErrNotFound
	}
	m.mu.Lock()
	t, err := m.store.GetTask(id)
	if err != nil {
		m.mu.Unlock()
		return TaskView{}, err
	}
	if t.Committed || t.State == StateCompleted {
		m.mu.Unlock()
		return m.view(t), nil
	}
	if t.State == StateCanceled || t.State == StateInterrupted {
		m.mu.Unlock()
		return m.view(t), nil
	}
	h := m.handles[id]
	if h == nil {
		m.mu.Unlock()
		return m.view(t), nil
	}
	h.cancelReq = true
	h.cancel()
	h.cond.Broadcast()
	t.CancelRequested = true
	t.UpdatedAt = time.Now().UTC()
	_ = m.store.SaveTask(t)
	m.mu.Unlock()

	select {
	case <-h.done:
	case <-time.After(10 * time.Second):
		// The pipeline should observe cancellation at its next checkpoint;
		// a hung task is still reported truthfully instead of being claimed as
		// canceled.
	}

	m.mu.Lock()
	defer m.mu.Unlock()
	t, err = m.store.GetTask(id)
	if err != nil {
		return TaskView{}, err
	}
	return m.view(t), nil
}

// checkpoint pauses at the named point if the caller requested it. It is only
// called while holding m.mu. Manual pausing (not wall-clock timing) drives the
// race demonstrations: the pipeline blocks here until Resume or Cancel.
func (m *Manager) checkpoint(h *taskHandle, t *TaskMeta, point string) bool {
	for {
		if h.dead || h.cancelReq {
			return false
		}
		if !hasPoint(t.PauseAt, point) {
			return true
		}
		if t.PausedAt == "" {
			t.PausedAt = point
			t.State = StatePaused
			t.UpdatedAt = time.Now().UTC()
			if p := t.Phases[t.CurrentPhase]; p != nil && (p.State == PhaseRunning || p.State == PhasePending) {
				p.State = PhasePaused
				p.Detail = "在检查点 " + point + " 暂停"
			}
			_ = m.store.SaveTask(*t)
		}
		h.cond.Wait() // atomically releases m.mu while paused
		if h.cancelReq {
			return false
		}
		if h.resumed {
			h.resumed = false
			t.PausedAt = ""
			return true
		}
	}
}

func hasPoint(points []string, point string) bool {
	for _, p := range points {
		if p == point {
			return true
		}
	}
	return false
}

func (m *Manager) run(t TaskMeta, h *taskHandle) {
	defer close(h.done)
	defer func() {
		m.mu.Lock()
		if cur, ok := m.handles[t.ID]; ok && cur == h {
			delete(m.handles, t.ID)
		}
		m.mu.Unlock()
	}()
	committed := false
	defer func() {
		if !committed && !h.dead {
			m.cleanupUnpublished(t.ID)
		}
	}()

	// ---- collect ----
	if !m.advance(h, &t, PhaseCollect) {
		return
	}
	if err := m.collect(h, t); err != nil {
		m.finishPhaseError(&t, PhaseCollect, err)
		return
	}
	m.mu.Lock()
	if h.dead {
		m.mu.Unlock()
		return
	}
	if h.cancelReq {
		m.markCanceledLocked(&t)
		m.mu.Unlock()
		return
	}
	m.donePhase(&t, PhaseCollect)
	if !m.checkpoint(h, &t, PauseAfterCollect) {
		if !h.dead {
			m.markCanceledLocked(&t)
		}
		m.mu.Unlock()
		return
	}
	m.mu.Unlock()

	// ---- pack ----
	if !m.advance(h, &t, PhasePack) {
		return
	}
	artifact, err := m.pack(h, t)
	m.mu.Lock()
	if err != nil {
		if h.dead {
			m.mu.Unlock()
			return
		}
		if errors.Is(err, context.Canceled) || h.cancelReq {
			m.markCanceledLocked(&t)
			m.mu.Unlock()
			return
		}
		m.failLocked(&t, PhasePack, err)
		m.mu.Unlock()
		return
	}
	m.donePhase(&t, PhasePack)
	if !m.checkpoint(h, &t, PauseAfterPack) {
		if !h.dead {
			m.markCanceledLocked(&t)
			_ = os.Remove(artifact.path)
		}
		m.mu.Unlock()
		return
	}
	m.mu.Unlock()

	// ---- publish ----
	if !m.advance(h, &t, PhasePublish) {
		if !h.dead {
			_ = os.Remove(artifact.path)
		}
		return
	}
	m.mu.Lock()
	if !m.checkpoint(h, &t, PauseBeforeRename) {
		if !h.dead {
			m.markCanceledLocked(&t)
			_ = os.Remove(artifact.path)
		}
		m.mu.Unlock()
		return
	}
	if h.cancelReq {
		m.markCanceledLocked(&t)
		m.mu.Unlock()
		_ = os.Remove(artifact.path)
		return
	}
	// Verify the exact staged bytes that the rename is about to publish.
	if err := verifyArtifact(artifact); err != nil {
		m.failLocked(&t, PhasePublish, err)
		m.mu.Unlock()
		_ = os.Remove(artifact.path)
		return
	}
	// The commit point: a single atomic rename performed under the state lock.
	// A Cancel racing this either takes the lock first (discarding the temp
	// zip) or runs after and observes Committed, so it must report completed.
	final := m.store.ReservedPath("downloads", t.ID+".zip")
	if err := os.Rename(artifact.path, final); err != nil {
		m.failLocked(&t, PhasePublish, fmt.Errorf("atomic publish rename: %w", err))
		m.mu.Unlock()
		_ = os.Remove(artifact.path)
		return
	}
	_ = syncDir(filepath.Dir(final))
	now := time.Now().UTC()
	t.Committed = true
	t.State = StateCompleted
	t.CompletedAt = &now
	t.CurrentPhase = ""
	t.DownloadName = downloadName(t)
	t.DownloadURL = "/downloads/" + t.ID + ".zip"
	t.Phases[PhasePublish].State = PhaseDone
	fin := now
	t.Phases[PhasePublish].FinishedAt = &fin
	t.UpdatedAt = now
	_ = m.store.SaveTask(t)
	committed = true
	m.mu.Unlock()

	_ = os.RemoveAll(m.store.ReservedPath("snapshots", t.ID))
	_ = os.RemoveAll(m.store.ReservedPath("exporting", t.ID))
}

func (m *Manager) advance(h *taskHandle, t *TaskMeta, phase string) bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	if h.dead {
		return false
	}
	// A cancel requested while the pipeline was between phases still wins.
	if h.cancelReq {
		m.markCanceledLocked(t)
		return false
	}
	if t.State == StateCanceled || t.State == StateCompleted {
		return false
	}
	t.State = stateForPhase(phase)
	t.CurrentPhase = phase
	t.PausedAt = ""
	t.UpdatedAt = time.Now().UTC()
	p := t.Phases[phase]
	if p == nil {
		p = &PhaseView{}
		t.Phases[phase] = p
	}
	p.State = PhaseRunning
	now := time.Now().UTC()
	if p.StartedAt == nil {
		nowCopy := now
		p.StartedAt = &nowCopy
	}
	_ = m.store.SaveTask(*t)
	return true
}

func stateForPhase(phase string) string {
	switch phase {
	case PhaseCollect:
		return StateCollecting
	case PhasePack:
		return StatePacking
	default:
		return StatePublishing
	}
}

func (m *Manager) donePhase(t *TaskMeta, phase string) {
	p := t.Phases[phase]
	if p == nil {
		p = &PhaseView{}
		t.Phases[phase] = p
	}
	now := time.Now().UTC()
	p.State = PhaseDone
	p.FinishedAt = &now
	t.UpdatedAt = now
	_ = m.store.SaveTask(*t)
}

func (m *Manager) markCanceledLocked(t *TaskMeta) {
	now := time.Now().UTC()
	if phase := t.CurrentPhase; phase != "" {
		if p := t.Phases[phase]; p != nil && (p.State == PhaseRunning || p.State == PhasePaused || p.State == PhasePending) {
			p.State = PhaseCanceled
			fin := now
			p.FinishedAt = &fin
		}
	}
	t.State = StateCanceled
	t.CanceledAt = &now
	t.UpdatedAt = now
	t.CancelRequested = false
	t.PausedAt = ""
	t.CurrentPhase = ""
	_ = m.store.SaveTask(*t)
}

func (m *Manager) failLocked(t *TaskMeta, phase string, err error) {
	now := time.Now().UTC()
	if t.Phases[phase] != nil {
		t.Phases[phase].State = PhaseFailed
		fin := now
		t.Phases[phase].FinishedAt = &fin
	}
	t.State = StateFailed
	t.Error = err.Error()
	t.UpdatedAt = now
	_ = m.store.SaveTask(*t)
	_ = os.RemoveAll(m.store.ReservedPath("snapshots", t.ID))
}

func (m *Manager) finishPhaseError(t *TaskMeta, phase string, err error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if errors.Is(err, context.Canceled) {
		m.markCanceledLocked(t)
		return
	}
	m.failLocked(t, phase, err)
}

// collect verifies the private snapshot copy. It reads only files owned by this
// task, never the live document.
func (m *Manager) collect(h *taskHandle, t TaskMeta) error {
	man, err := readSnapshot(m.dataDir, t.ID)
	if err != nil {
		return err
	}
	root := m.store.ReservedPath("snapshots", t.ID)
	for _, p := range man.Pages {
		if err := sleepCancelable(h.ctx, time.Millisecond); err != nil {
			return err
		}
		if p.BodyPath == "" {
			return errors.New("snapshot page missing body path")
		}
		if _, err := os.Stat(filepath.Join(root, filepath.FromSlash(p.BodyPath))); err != nil {
			return fmt.Errorf("snapshot page %s: %w", p.ID, err)
		}
	}
	for _, a := range man.Attachments {
		if _, err := os.Stat(filepath.Join(root, filepath.FromSlash(a.Path))); err != nil {
			return fmt.Errorf("snapshot attachment %s: %w", a.ID, err)
		}
	}
	return nil
}

// pack writes a standard ZIP to a private temporary file. Nothing is visible
// under downloads/ until the caller renames it.
func (m *Manager) pack(h *taskHandle, t TaskMeta) (*stagedArtifact, error) {
	man, err := readSnapshot(m.dataDir, t.ID)
	if err != nil {
		return nil, err
	}
	exportRoot := m.store.ReservedPath("exporting", t.ID)
	if err := os.MkdirAll(exportRoot, 0o755); err != nil {
		return nil, err
	}
	snapRoot := m.store.ReservedPath("snapshots", t.ID)
	zipAtts := map[string]string{}
	pub := PublicationManifest{
		Format: "offline-export", TaskID: t.ID, ExportName: t.Name,
		DocumentID: man.DocumentID, DocumentName: man.DocumentName,
		DocumentRevision: man.DocumentRevision, CreatedAt: man.CreatedAt,
	}
	zipPaths := attachmentZipPaths(man.Attachments)
	for i := range man.Attachments {
		zipAtts[man.Attachments[i].ID] = zipPaths[man.Attachments[i].ID]
	}
	present := map[string]bool{}
	for _, a := range man.Attachments {
		present[a.ID] = true
		pub.Attachments = append(pub.Attachments, PublicationAttachment{
			Present: true, ID: a.ID, Name: a.Name, ContentType: a.ContentType,
			Size: a.Size, SHA256: a.SHA256, Path: zipPaths[a.ID],
		})
	}
	// Pages may reference an attachment that is no longer present in the
	// snapshot (e.g. deleted before submit). Keep the reference traceable.
	var refOrder []string
	for _, p := range man.Pages {
		for _, ref := range p.Attachments {
			if !present[ref] && !containsString(refOrder, ref) {
				refOrder = append(refOrder, ref)
			}
		}
	}
	for _, ref := range refOrder {
		pub.Attachments = append(pub.Attachments, PublicationAttachment{Present: false, ID: ref})
	}
	for _, p := range man.Pages {
		pageZip := "pages/" + path.Base(filepath.FromSlash(p.BodyPath))
		pub.Pages = append(pub.Pages, PublicationPage{
			ID: p.ID, Title: p.Title, Path: pageZip,
			SHA256: p.BodySHA256, Refs: p.Refs, Attachments: p.Attachments,
		})
	}

	tmp, err := os.CreateTemp(m.store.ReservedPath("staging"), t.ID+"-*.zip.tmp")
	if err != nil {
		return nil, err
	}
	tmpName := tmp.Name()
	fail := func(err error) (*stagedArtifact, error) {
		tmp.Close()
		os.Remove(tmpName)
		return nil, err
	}
	zw := zip.NewWriter(tmp)
	writeBytes := func(name string, b []byte) error {
		w, err := zw.CreateHeader(&zip.FileHeader{Name: name, Method: zip.Deflate, Modified: time.Now().UTC()})
		if err != nil {
			return err
		}
		_, err = w.Write(b)
		return err
	}
	if err := func() error {
		if err := sleepCancelable(h.ctx, time.Millisecond); err != nil {
			return err
		}
		if err := writeBytes("manifest.json", mustJSON(pub)); err != nil {
			return err
		}
		for _, p := range man.Pages {
			body, err := os.ReadFile(filepath.Join(snapRoot, filepath.FromSlash(p.BodyPath)))
			if err != nil {
				return fmt.Errorf("read snapshot page: %w", err)
			}
			if digestBytes(body) != p.BodySHA256 {
				return fmt.Errorf("snapshot page %s changed", p.ID)
			}
			pageZip := "pages/" + path.Base(filepath.FromSlash(p.BodyPath))
			if err := writeBytes(pageZip, body); err != nil {
				return err
			}
			if err := sleepCancelable(h.ctx, time.Millisecond); err != nil {
				return err
			}
		}
		for _, a := range man.Attachments {
			body, err := os.ReadFile(filepath.Join(snapRoot, filepath.FromSlash(a.Path)))
			if err != nil {
				return fmt.Errorf("read snapshot attachment: %w", err)
			}
			if digestBytes(body) != a.SHA256 {
				return fmt.Errorf("snapshot attachment %s changed", a.ID)
			}
			if err := writeBytes(zipPaths[a.ID], body); err != nil {
				return err
			}
			if err := sleepCancelable(h.ctx, time.Millisecond); err != nil {
				return err
			}
		}
		return nil
	}(); err != nil {
		_ = zw.Close()
		return fail(err)
	}
	if err := zw.Close(); err != nil {
		return fail(err)
	}
	if err := tmp.Sync(); err != nil {
		return fail(err)
	}
	if err := tmp.Close(); err != nil {
		_ = os.Remove(tmpName)
		return nil, err
	}
	if h.ctx.Err() != nil {
		_ = os.Remove(tmpName)
		return nil, h.ctx.Err()
	}
	st, err := os.Stat(tmpName)
	if err != nil {
		_ = os.Remove(tmpName)
		return nil, err
	}
	if err := verifyZipFile(tmpName); err != nil {
		_ = os.Remove(tmpName)
		return nil, fmt.Errorf("staged zip invalid: %w", err)
	}
	sum, err := fileSHA256(tmpName)
	if err != nil {
		_ = os.Remove(tmpName)
		return nil, err
	}
	return &stagedArtifact{path: tmpName, sha: sum, size: st.Size()}, nil
}

func verifyArtifact(a *stagedArtifact) error {
	st, err := os.Stat(a.path)
	if err != nil {
		return fmt.Errorf("staged artifact missing: %w", err)
	}
	if st.Size() != a.size {
		return fmt.Errorf("staged artifact size changed: %d != %d", st.Size(), a.size)
	}
	sum, err := fileSHA256(a.path)
	if err != nil {
		return err
	}
	if sum != a.sha {
		return fmt.Errorf("staged artifact digest changed before publish")
	}
	return verifyZipFile(a.path)
}

func fileSHA256(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func verifyZipFile(path string) error {
	zr, err := zip.OpenReader(path)
	if err != nil {
		return err
	}
	defer zr.Close()
	if len(zr.File) == 0 {
		return errors.New("zip has no entries")
	}
	seen := map[string]bool{}
	for _, f := range zr.File {
		if f.Name == "" || strings.HasPrefix(f.Name, "/") || strings.Contains(f.Name, "\\") {
			return fmt.Errorf("unsafe zip entry %q", f.Name)
		}
		if seen[f.Name] {
			return fmt.Errorf("duplicate zip entry %q", f.Name)
		}
		seen[f.Name] = true
	}
	return nil
}

func syncDir(dir string) error {
	f, err := os.Open(dir)
	if err != nil {
		return err
	}
	defer f.Close()
	return f.Sync()
}

func mustJSON(v any) []byte {
	b, _ := json.MarshalIndent(v, "", "  ")
	return b
}

func containsString(list []string, want string) bool {
	for _, v := range list {
		if v == want {
			return true
		}
	}
	return false
}
