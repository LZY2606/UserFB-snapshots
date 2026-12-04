package wizard

import (
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"sync/atomic"
	"time"
)

// ErrCanceled signals that a run was stopped by the user at a boundary/gate.
var ErrCanceled = errors.New("wizard: installation canceled")

// ErrAlreadyRunning is returned when a second run starts while one is active.
var ErrAlreadyRunning = errors.New("wizard: another installation run is active")

// Engine executes plans against one fixed root and owns the journal store.
type Engine struct {
	root  string
	store *Store
	sink  EventSink

	// CrashFunc, when set, is invoked after a "crash" fault step is fully
	// journaled. The CLI wires it to os.Exit to simulate process death.
	CrashFunc func()

	jmu     sync.Mutex
	journal *Journal
	plan    *Plan

	runMu     sync.Mutex
	running   atomic.Bool
	cancelAt  atomic.Bool
	cancelMu  sync.Mutex
	cancelCh  chan struct{}
	cancelOne *sync.Once

	gateMu sync.Mutex
	gates  map[string]chan struct{}

	pkgDir string
	pkg    *PackageManifest
}

// Open creates (or reopens) the engine for root and loads an existing journal
// when present. A journal left in StatusRunning means the previous process
// was interrupted.
func Open(root string, sink EventSink) (*Engine, error) {
	store, err := OpenStore(root)
	if err != nil {
		return nil, err
	}
	e := &Engine{
		root:  store.Root,
		store: store,
		sink:  sink,
		gates: map[string]chan struct{}{},
	}
	j, err := store.LoadJournal()
	if err != nil {
		return nil, err
	}
	if j == nil {
		j = e.newJournal()
		if err := store.SaveJournal(j); err != nil {
			return nil, err
		}
	}
	j.Root = e.root
	j.StateDir = store.Dir
	e.journal = j
	e.plan = planFromJournal(j)
	return e, nil
}

func (e *Engine) newJournal() *Journal {
	return &Journal{
		Version:   JournalVersion,
		SessionID: newSessionID(),
		CreatedAt: time.Now(),
		Root:      e.root,
		StateDir:  e.store.Dir,
		Status:    StatusNew,
		Steps:     []*Step{},
		Conflicts: []Conflict{},
	}
}

func newSessionID() string {
	b := make([]byte, 8)
	_, _ = rand.Read(b)
	return time.Now().Format("20060102-150405") + "-" + hex.EncodeToString(b)
}

// Root returns the enforced install root (absolute).
func (e *Engine) Root() string { return e.root }

// IsRunning reports whether a run is active in this process.
func (e *Engine) IsRunning() bool { return e.running.Load() }

// AttachPackage loads and verifies a package, builds its plan and attaches
// it to a fresh journal. When the journal already contains steps (process
// restart / recovery), the recorded steps and their statuses are preserved;
// only package metadata and source resolution are wired up.
func (e *Engine) AttachPackage(pkgDir string) (*Plan, error) {
	pkg, err := LoadPackage(pkgDir)
	if err != nil {
		return nil, err
	}
	e.jmu.Lock()
	e.pkgDir = pkgDir
	e.pkg = pkg
	j := e.journal
	if len(j.Steps) > 0 {
		// Recovery path: never rebuild over the recoverable journal.
		j.PackageDir = pkgDir
		j.PackageName = pkg.Name
		j.PackageVersion = pkg.Version
		e.plan = planFromJournal(j)
		plan := cloneJSON(e.plan)
		_ = e.store.SaveJournal(j)
		e.jmu.Unlock()
		return plan, nil
	}
	e.jmu.Unlock()

	plan, err := BuildPlan(e.root, pkgDir, pkg)
	if err != nil {
		return nil, err
	}
	e.jmu.Lock()
	e.plan = plan
	j.PackageDir = pkgDir
	j.PackageName = pkg.Name
	j.PackageVersion = pkg.Version
	j.Steps = plan.Steps
	j.PlanDigest = PlanDigest(plan.Steps)
	if j.Status == StatusNew || j.Status == "" {
		j.Status = StatusNew
	}
	err = e.store.SaveJournal(j)
	e.jmu.Unlock()
	if err != nil {
		return nil, err
	}
	return plan, nil
}

// RebuildPlan regenerates the plan from the package and replaces the
// journal's step list. It is used after demo seeding / explicit reset when
// no run state must be preserved.
func (e *Engine) RebuildPlan() (*Plan, error) {
	e.jmu.Lock()
	defer e.jmu.Unlock()
	if e.pkg == nil || e.pkgDir == "" {
		return cloneJSON(e.plan), nil
	}
	plan, err := BuildPlan(e.root, e.pkgDir, e.pkg)
	if err != nil {
		return nil, err
	}
	e.plan = plan
	e.journal.Steps = plan.Steps
	e.journal.PlanDigest = PlanDigest(plan.Steps)
	if e.journal.Status == "" {
		e.journal.Status = StatusNew
	}
	if err := e.store.SaveJournal(e.journal); err != nil {
		return nil, err
	}
	return cloneJSON(plan), nil
}

// AttachInline installs a protocol/check-supplied step list.
func (e *Engine) AttachInline(specs []InlineStepSpec) (*Plan, error) {
	steps, err := NormalizeInlinePlan(e.root, specs)
	if err != nil {
		return nil, err
	}
	plan := &Plan{Root: e.root, Steps: steps, BuiltAt: time.Now()}
	plan.Groups = groupSteps(steps)
	plan.Disk = estimateInlineDisk(e.root, e.store.Dir, steps)
	e.jmu.Lock()
	e.plan = plan
	j := e.journal
	j.Steps = steps
	j.PlanDigest = PlanDigest(steps)
	if j.Status == StatusNew || j.Status == "" {
		j.Status = StatusNew
	}
	err = e.store.SaveJournal(j)
	e.jmu.Unlock()
	if err != nil {
		return nil, err
	}
	return plan, nil
}

func groupSteps(steps []*Step) PlanGroups {
	g := PlanGroups{New: []*Step{}, Overwrite: []*Step{}, Config: []*Step{}, Dirs: []*Step{}}
	for _, s := range steps {
		switch s.Kind {
		case KindMkdir:
			g.Dirs = append(g.Dirs, s)
		case KindWrite:
			switch s.Category {
			case CatConfig:
				g.Config = append(g.Config, s)
			case CatOverwrite:
				g.Overwrite = append(g.Overwrite, s)
			default:
				g.New = append(g.New, s)
			}
		}
	}
	return g
}

func estimateInlineDisk(root, stateDir string, steps []*Step) DiskEstimate {
	var content, backup int64
	for _, s := range steps {
		if s.Kind != KindWrite {
			continue
		}
		if b, err := inlinePayloadBytes(s); err == nil {
			content += int64(len(b))
		}
		if s.ExistsBefore {
			backup += s.SizeBefore
		}
	}
	state := dirSize(stateDir)
	free := diskFreeBytes(root)
	peak := content + backup + state + LogHeadroom
	enough := true
	if free >= 0 {
		enough = free >= peak
	}
	return DiskEstimate{NewContentBytes: content, BackupBytes: backup, StateBytes: state, LogHeadroom: LogHeadroom, PeakBytes: peak, FreeBytes: free, Enough: enough}
}

func inlinePayloadBytes(s *Step) ([]byte, error) {
	if len(s.ContentB64) > 0 {
		return base64.StdEncoding.DecodeString(s.ContentB64)
	}
	if s.ContentText != "" {
		return []byte(s.ContentText), nil
	}
	return nil, errors.New("no inline content")
}

func planFromJournal(j *Journal) *Plan {
	p := &Plan{Root: j.Root, Steps: j.Steps, BuiltAt: time.Now()}
	p.Groups = groupSteps(j.Steps)
	return p
}

// SnapshotJournal returns a JSON-deep copy of the current journal safe to
// marshal from another goroutine.
func (e *Engine) SnapshotJournal() *Journal {
	e.jmu.Lock()
	defer e.jmu.Unlock()
	return cloneJSON(e.journal)
}

// PlanView returns a deep copy of the current plan for API responses.
func (e *Engine) PlanView() *Plan {
	e.jmu.Lock()
	defer e.jmu.Unlock()
	if e.plan == nil {
		return &Plan{Root: e.root}
	}
	return cloneJSON(e.plan)
}

// Summary returns the compact recovery summary.
func (e *Engine) Summary() JournalSummary {
	j := e.SnapshotJournal()
	sum := JournalSummary{
		SessionID: j.SessionID, Status: j.Status, Root: j.Root,
		PackageName: j.PackageName, PackageVersion: j.PackageVersion,
		TotalSteps: len(j.Steps), ConflictCount: len(j.Conflicts),
		HasRollback: j.Rollback != nil, UpdatedAt: j.UpdatedAt,
		DoneIDs: []string{}, PendingIDs: []string{}, FailedIDs: []string{},
	}
	for _, s := range j.Steps {
		switch s.Status {
		case StepDone:
			sum.DoneIDs = append(sum.DoneIDs, s.ID)
		case StepFailed:
			sum.FailedIDs = append(sum.FailedIDs, s.ID)
		default:
			sum.PendingIDs = append(sum.PendingIDs, s.ID)
		}
	}
	sum.Recoverable = j.Status == StatusRunning
	return sum
}

func cloneJSON[T any](in *T) *T {
	if in == nil {
		return nil
	}
	raw, err := json.Marshal(in)
	if err != nil {
		return nil
	}
	var out T
	if err := json.Unmarshal(raw, &out); err != nil {
		return nil
	}
	return &out
}

func cloneStep(s *Step) *Step { return cloneJSON(s) }

func (e *Engine) emit(ev Event) {
	if ev.Time.IsZero() {
		ev.Time = time.Now()
	}
	if e.store != nil {
		_ = e.store.AppendEvent(ev)
	}
	if e.sink != nil {
		e.sink(ev)
	}
}

// Cancel requests cancellation at the next step boundary (and unblocks any
// gate). It is safe to call from another goroutine.
func (e *Engine) Cancel() {
	e.cancelAt.Store(true)
	e.jmu.Lock()
	e.journal.CancelRequested = true
	_ = e.store.SaveJournal(e.journal)
	e.jmu.Unlock()

	e.cancelMu.Lock()
	ch := e.cancelCh
	once := e.cancelOne
	e.cancelMu.Unlock()
	if ch != nil && once != nil {
		once.Do(func() { close(ch) })
	}
}

// ReleaseGate releases a waiting gate step by id.
func (e *Engine) ReleaseGate(id string) bool {
	e.gateMu.Lock()
	ch, ok := e.gates[id]
	if ok {
		delete(e.gates, id)
	}
	e.gateMu.Unlock()
	if ok {
		close(ch)
	}
	return ok
}

func (e *Engine) cancelChannel() <-chan struct{} {
	e.cancelMu.Lock()
	defer e.cancelMu.Unlock()
	return e.cancelCh
}

// Run executes the plan. On cancel or step failure it performs reverse
// rollback and always emits a terminal "finished" event. It returns
// ErrAlreadyRunning when a run is already active; execution errors are
// recorded in the journal rather than returned (rollback is attempted).
func (e *Engine) Run(opts RunOptions) error {
	if !e.runMu.TryLock() {
		return ErrAlreadyRunning
	}
	defer e.runMu.Unlock()
	e.running.Store(true)
	defer e.running.Store(false)

	ch := make(chan struct{})
	once := &sync.Once{}
	e.cancelMu.Lock()
	e.cancelCh = ch
	e.cancelOne = once
	e.cancelMu.Unlock()
	e.cancelAt.Store(false)
	e.gateMu.Lock()
	e.gates = map[string]chan struct{}{}
	e.gateMu.Unlock()

	delay := opts.Delay
	if delay == 0 && opts.DelayMS > 0 {
		delay = time.Duration(opts.DelayMS) * time.Millisecond
	}

	e.setStatus(StatusRunning)
	e.emit(Event{Type: "run-start", Status: StatusRunning, Message: "开始执行安装计划"})

	for _, s := range e.journal.Steps {
		if opts.Resume && s.Status == StepDone {
			e.emit(Event{Type: "step-skip", StepID: s.ID, Seq: s.Seq, Step: cloneStep(s), Message: "日志显示该步骤已完成，跳过，不重复执行"})
			continue
		}
		if e.cancelAt.Load() {
			return e.finishWithRollback("user-cancel")
		}

		e.markRunning(s)
		if delay > 0 {
			time.Sleep(delay)
		}

		res, err := e.execStep(s, opts.Fault)
		if err != nil {
			if errors.Is(err, ErrCanceled) || e.cancelAt.Load() {
				e.markFailed(s, ErrCanceled)
				return e.finishWithRollback("user-cancel")
			}
			e.markFailed(s, err)
			return e.finishWithRollback("step-failed:" + s.ID)
		}
		e.markDone(s, res)

		// Controllable process-kill fault: the step is durable in the journal
		// before we die, exactly like a real interruption.
		if opts.Fault != nil && opts.Fault.StepID == s.ID && opts.Fault.Kind == "crash" && e.CrashFunc != nil {
			e.emit(Event{Type: "crash", StepID: s.ID, Message: "注入进程中断点：立即退出（日志已落盘）"})
			e.CrashFunc()
			// CrashFunc is expected to exit; if it returns, stop here.
			return nil
		}

		if e.cancelAt.Load() {
			return e.finishWithRollback("user-cancel")
		}
	}

	e.setStatus(StatusCompleted)
	e.emit(Event{Type: "finished", Status: StatusCompleted, Journal: e.SnapshotJournal(), Message: "安装全部步骤完成"})
	return nil
}

func (e *Engine) finishWithRollback(reason string) error {
	rep := e.Rollback(reason)
	j := e.SnapshotJournal()
	e.emit(Event{Type: "finished", Status: j.Status, Report: rep, Journal: j, Message: "已按反序完成恢复"})
	return nil
}

func (e *Engine) setStatus(status string) {
	e.jmu.Lock()
	e.journal.Status = status
	_ = e.store.SaveJournal(e.journal)
	e.jmu.Unlock()
	e.emit(Event{Type: "status", Status: status})
}

func (e *Engine) markRunning(s *Step) {
	now := time.Now()
	e.jmu.Lock()
	s.Status = StepRunning
	s.Attempts++
	s.StartedAt = &now
	s.Error = ""
	_ = e.store.SaveJournal(e.journal)
	clone := cloneStep(s)
	e.jmu.Unlock()
	e.emit(Event{Type: "step-start", StepID: s.ID, Seq: s.Seq, Step: clone, Message: s.Label})
}

func (e *Engine) markDone(s *Step, res *StepResult) {
	now := time.Now()
	e.jmu.Lock()
	s.Status = StepDone
	s.Executions++
	s.FinishedAt = &now
	s.Result = res
	s.Error = ""
	_ = e.store.SaveJournal(e.journal)
	clone := cloneStep(s)
	e.jmu.Unlock()
	e.emit(Event{Type: "step-done", StepID: s.ID, Seq: s.Seq, Step: clone, Message: fmt.Sprintf("完成：%s", s.Label)})
}

func (e *Engine) markFailed(s *Step, err error) {
	now := time.Now()
	e.jmu.Lock()
	s.Status = StepFailed
	s.FinishedAt = &now
	s.Error = err.Error()
	_ = e.store.SaveJournal(e.journal)
	clone := cloneStep(s)
	e.jmu.Unlock()
	e.emit(Event{Type: "step-failed", StepID: s.ID, Seq: s.Seq, Step: clone, Message: "步骤失败：" + err.Error()})
}

// execStep performs one action. It must not mutate journal state.
func (e *Engine) execStep(s *Step, fault *Fault) (*StepResult, error) {
	if fault != nil && fault.StepID == s.ID && fault.Kind != "crash" {
		msg := fault.Message
		if msg == "" {
			msg = fmt.Sprintf("可控失败点：步骤 %s 注入写入错误（模拟磁盘 I/O 故障）", s.ID)
		}
		return nil, errors.New(msg)
	}
	switch s.Kind {
	case KindMkdir:
		return e.execMkdir(s)
	case KindBackup:
		return e.execBackup(s)
	case KindWrite:
		return e.execWrite(s)
	case KindFault:
		msg := s.FaultMessage
		if msg == "" {
			msg = "脚本化故障点：安装在此步骤按预期失败"
		}
		return nil, errors.New(msg)
	case KindGate:
		return e.execGate(s)
	default:
		return nil, fmt.Errorf("未知步骤类型 %q", s.Kind)
	}
}

func (e *Engine) execMkdir(s *Step) (*StepResult, error) {
	abs, err := SafeJoin(e.root, s.Rel)
	if err != nil {
		return nil, err
	}
	if info, err := os.Lstat(abs); err == nil {
		if !info.IsDir() {
			return nil, fmt.Errorf("路径 %s 已存在且不是目录", s.Rel)
		}
		// Pre-existing directory: rollback must never delete it.
		return &StepResult{Path: abs, Rel: s.Rel, Existed: true}, nil
	} else if !os.IsNotExist(err) {
		return nil, err
	}
	mode := os.FileMode(s.Mode)
	if mode == 0 {
		mode = 0o755
	}
	if err := os.MkdirAll(abs, mode); err != nil {
		return nil, err
	}
	return &StepResult{Path: abs, Rel: s.Rel, CreatedDir: true}, nil
}

func (e *Engine) execBackup(s *Step) (*StepResult, error) {
	abs, err := SafeJoin(e.root, s.Rel)
	if err != nil {
		return nil, err
	}
	meta, bak, metaPath, err := e.store.WriteBackup(s, s.Rel, abs)
	if err != nil {
		return nil, err
	}
	return &StepResult{
		Path: abs, Rel: s.Rel, Existed: true,
		OrigSHA: meta.SHA256, OrigMode: meta.Mode, OrigModTime: meta.ModTime,
		BackupFile: bak, BackupMeta: metaPath,
	}, nil
}

func (e *Engine) stepPayload(s *Step) ([]byte, error) {
	if len(s.ContentB64) > 0 {
		return base64.StdEncoding.DecodeString(s.ContentB64)
	}
	if s.ContentText != "" {
		return []byte(s.ContentText), nil
	}
	if s.SourceRel != "" {
		if e.pkgDir == "" {
			return nil, errors.New("步骤引用包内文件但未挂载安装包目录")
		}
		src, err := SafeJoin(e.pkgDir, s.SourceRel)
		if err != nil {
			return nil, err
		}
		b, err := os.ReadFile(src)
		if err != nil {
			return nil, err
		}
		if s.Template {
			b = RenderTemplate(b, s.Values)
		}
		return b, nil
	}
	return nil, fmt.Errorf("步骤 %s 没有可写入的内容", s.ID)
}

func (e *Engine) execWrite(s *Step) (*StepResult, error) {
	data, err := e.stepPayload(s)
	if err != nil {
		return nil, err
	}
	target, err := SafeJoin(e.root, s.Rel)
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
		return nil, err
	}
	mode := os.FileMode(s.Mode)
	if mode == 0 {
		mode = 0o644
	}

	res := &StepResult{Path: target, Rel: s.Rel}

	// Snapshot whatever is currently at the target before replacing it.
	if info, err := os.Lstat(target); err == nil {
		if !info.Mode().IsRegular() {
			return nil, fmt.Errorf("目标 %s 已存在且不是常规文件", s.Rel)
		}
		res.Existed = true
		res.OrigMode = uint32(info.Mode().Perm())
		res.OrigModTime = info.ModTime()
		if sum, err := SHA256File(target); err == nil {
			res.OrigSHA = sum
		}
		if bk := e.findBackupFor(s); bk != nil && bk.Result != nil && bk.Result.BackupFile != "" {
			// Reuse the explicit preceding backup step's artifact.
			res.BackupFile = bk.Result.BackupFile
			res.BackupMeta = bk.Result.BackupMeta
			res.BackupStepID = bk.ID
			if m, err := ReadBackupMeta(bk.Result.BackupMeta); err == nil {
				res.OrigSHA = m.SHA256
				res.OrigMode = m.Mode
				res.OrigModTime = m.ModTime
			}
		} else {
			meta, bak, metaPath, err := e.store.WriteBackup(s, s.Rel, target)
			if err != nil {
				return nil, fmt.Errorf("创建覆盖备份失败: %w", err)
			}
			res.BackupFile = bak
			res.BackupMeta = metaPath
			res.BackupCreated = true
			res.OrigSHA = meta.SHA256
			res.OrigMode = meta.Mode
			res.OrigModTime = meta.ModTime
		}
	}

	// Atomic replace: temp file in the same directory, fsync, rename.
	tmp, err := os.CreateTemp(filepath.Dir(target), ".wizard-write-*")
	if err != nil {
		return nil, err
	}
	tmpName := tmp.Name()
	cleanupTmp := func() { _ = os.Remove(tmpName) }
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		cleanupTmp()
		return nil, err
	}
	if err := tmp.Chmod(mode); err != nil {
		tmp.Close()
		cleanupTmp()
		return nil, err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		cleanupTmp()
		return nil, err
	}
	if err := tmp.Close(); err != nil {
		cleanupTmp()
		return nil, err
	}
	if err := os.Rename(tmpName, target); err != nil {
		cleanupTmp()
		return nil, err
	}
	if err := os.Chmod(target, mode); err != nil {
		return nil, err
	}
	sum, err := SHA256File(target)
	if err != nil {
		return nil, err
	}
	res.InstalledSHA = sum
	res.BytesWritten = int64(len(data))
	return res, nil
}

// findBackupFor locates the explicit backup step protecting s (same rel,
// preceding, completed). It reads the live journal under the engine mutex.
func (e *Engine) findBackupFor(s *Step) *Step {
	e.jmu.Lock()
	defer e.jmu.Unlock()
	if s.BackupStepID != "" {
		for _, b := range e.journal.Steps {
			if b.ID == s.BackupStepID && b.Kind == KindBackup && b.Status == StepDone {
				return b
			}
		}
	}
	var fallback *Step
	for _, b := range e.journal.Steps {
		if b.Kind == KindBackup && b.Rel == s.Rel && b.Status == StepDone {
			fallback = b
		}
	}
	return fallback
}

func (e *Engine) execGate(s *Step) (*StepResult, error) {
	ch := make(chan struct{})
	e.gateMu.Lock()
	e.gates[s.ID] = ch
	e.gateMu.Unlock()
	e.emit(Event{Type: "gate-waiting", StepID: s.ID, Seq: s.Seq, Step: cloneStep(s), Message: "屏障步骤等待外部放行"})
	select {
	case <-ch:
		return &StepResult{Rel: s.Rel}, nil
	case <-e.cancelChannel():
		return nil, ErrCanceled
	}
}

// Rollback reverses every completed step in reverse order. It is used both
// automatically after cancel/failure and manually after a restart.
func (e *Engine) Rollback(reason string) *RollbackReport {
	report := &RollbackReport{Reason: reason, StartedAt: time.Now(), Actions: []string{}, Restored: []string{}, Deleted: []string{}, Kept: []Conflict{}, Errors: []string{}}
	e.setStatus(StatusRollingBack)
	e.emit(Event{Type: "rollback-start", Message: "开始按步骤反序恢复：" + reason})

	// Use the live step pointers for result updates; API readers get clones.
	e.jmu.Lock()
	live := make([]*Step, len(e.journal.Steps))
	copy(live, e.journal.Steps)
	e.jmu.Unlock()

	for i := len(live) - 1; i >= 0; i-- {
		s := live[i]
		if s.Status != StepDone || s.Result == nil {
			continue
		}
		code, message, conflict := e.compensate(s)
		report.Actions = append(report.Actions, message)
		e.jmu.Lock()
		s.Result.Compensated = true
		if code != "" {
			s.Result.RestoreAction = code
		}
		switch code {
		case "restored-original":
			report.Restored = append(report.Restored, s.Rel)
		case "deleted-new-file", "deleted-new-dir":
			report.Deleted = append(report.Deleted, s.Rel)
		}
		if conflict != nil {
			e.journal.Conflicts = append(e.journal.Conflicts, *conflict)
			report.Kept = append(report.Kept, *conflict)
		}
		_ = e.store.SaveJournal(e.journal)
		clone := cloneStep(s)
		e.jmu.Unlock()

		e.emit(Event{Type: "rollback-action", StepID: s.ID, Step: clone, Message: message})
		if conflict != nil {
			c := *conflict
			e.emit(Event{Type: "conflict", Conflict: &c, StepID: s.ID, Message: conflict.Detail})
		}
	}

	finished := time.Now()
	report.FinishedAt = &finished
	terminal := StatusRolledBack
	if reason == "user-cancel" && len(report.Kept) == 0 && len(report.Errors) == 0 {
		terminal = StatusCancelled
	}
	if len(report.Kept) > 0 {
		terminal = StatusRollbackConflict
	}
	if len(report.Errors) > 0 {
		terminal = StatusRollbackFailed
	}
	e.jmu.Lock()
	e.journal.Rollback = report
	e.journal.Status = terminal
	_ = e.store.SaveJournal(e.journal)
	jclone := cloneJSON(e.journal)
	e.jmu.Unlock()

	e.emit(Event{Type: "rollback-done", Report: report, Status: terminal, Journal: jclone, Message: fmt.Sprintf("恢复完成：%d 个动作，%d 个冲突", len(report.Actions), len(report.Kept))})
	return report
}

// RollbackNow runs compensation outside a Run (e.g. right after restart).
func (e *Engine) RollbackNow(reason string) (*RollbackReport, error) {
	if !e.runMu.TryLock() {
		return nil, ErrAlreadyRunning
	}
	defer e.runMu.Unlock()
	e.running.Store(true)
	defer e.running.Store(false)
	rep := e.Rollback(reason)
	e.emit(Event{Type: "finished", Status: terminalStatus(rep), Report: rep, Journal: e.SnapshotJournal()})
	return rep, nil
}

func terminalStatus(r *RollbackReport) string {
	if len(r.Kept) > 0 {
		return StatusRollbackConflict
	}
	if len(r.Errors) > 0 {
		return StatusRollbackFailed
	}
	if r.Reason == "user-cancel" {
		return StatusCancelled
	}
	return StatusRolledBack
}

// compensate reverses one completed step. It returns a stable machine code
// (stored in StepResult.RestoreAction), a human-readable action message, and
// an optional conflict. Filesystem checks decide whether the target is still
// in the state our step left; a changed target is a conflict that must be
// preserved, never overwritten from backup.
func (e *Engine) compensate(s *Step) (code, message string, conflict *Conflict) {
	res := s.Result
	switch s.Kind {
	case KindMkdir:
		if !res.CreatedDir {
			return "kept-preexisting-dir", "保留安装前已存在的目录 " + s.Rel + "（不删除）", nil
		}
		entries, err := os.ReadDir(res.Path)
		if err != nil {
			if os.IsNotExist(err) {
				return "dir-gone", "新建目录 " + s.Rel + " 已不存在", nil
			}
			c := &Conflict{Path: s.Rel, AbsPath: res.Path, Type: ConflictRollbackError, StepID: s.ID, Detail: err.Error(), At: time.Now()}
			return "rollback-error", fmt.Sprintf("目录 %s 无法读取：%v", s.Rel, err), c
		}
		if len(entries) == 0 {
			if err := os.Remove(res.Path); err != nil {
				c := &Conflict{Path: s.Rel, AbsPath: res.Path, Type: ConflictRollbackError, StepID: s.ID, Detail: err.Error(), At: time.Now()}
				return "rollback-error", fmt.Sprintf("删除新建目录 %s 失败：%v", s.Rel, err), c
			}
			return "deleted-new-dir", "删除本次新建的空目录 " + s.Rel, nil
		}
		c := &Conflict{
			Path: s.Rel, AbsPath: res.Path, Type: ConflictDirNotEmpty, StepID: s.ID,
			Detail: fmt.Sprintf("目录 %s 在安装后含有 %d 个条目（可能由其他程序写入），保留目录与内容，未删除", s.Rel, len(entries)),
			At:     time.Now(),
		}
		return "kept-nonempty-dir", c.Detail, c

	case KindBackup:
		// The paired write step (later in reverse order) has already been
		// restored from this artifact; now remove the backup itself.
		if res.BackupFile != "" {
			_ = os.Remove(res.BackupFile)
		}
		if res.BackupMeta != "" {
			_ = os.Remove(res.BackupMeta)
		}
		return "backup-removed", "清理备份产物 " + filepath.Base(res.BackupFile), nil

	case KindWrite:
		return e.compensateWrite(s)

	case KindFault, KindGate:
		return "no-effect", "控制步骤 " + s.ID + " 无文件效果", nil
	}
	return "unknown", "未知步骤 " + s.ID, nil
}

func (e *Engine) compensateWrite(s *Step) (code, message string, conflict *Conflict) {
	res := s.Result
	target := res.Path
	curInfo, err := os.Lstat(target)
	if err != nil {
		if os.IsNotExist(err) {
			if res.Existed && res.BackupFile != "" {
				// The target vanished (external deletion). There is no live
				// modification to preserve; restore the original bytes.
				if rerr := e.restoreFromBackup(s); rerr != nil {
					c := &Conflict{Path: s.Rel, AbsPath: target, Type: ConflictRollbackError, StepID: s.ID, Detail: rerr.Error(), At: time.Now()}
					return "rollback-error", fmt.Sprintf("目标 %s 已缺失且备份恢复失败：%v", s.Rel, rerr), c
				}
				return "restored-original", "目标已被删除，按备份恢复原始字节与权限 " + s.Rel, nil
			}
			return "gone-new-file", "本次新建文件 " + s.Rel + " 已不存在，无需删除", nil
		}
		c := &Conflict{Path: s.Rel, AbsPath: target, Type: ConflictRollbackError, StepID: s.ID, Detail: err.Error(), At: time.Now()}
		return "rollback-error", fmt.Sprintf("检查目标 %s 失败：%v", s.Rel, err), c
	}
	if !curInfo.Mode().IsRegular() {
		c := &Conflict{
			Path: s.Rel, AbsPath: target, Type: ConflictExternalModified, StepID: s.ID,
			Detail: "目标类型发生变化，回滚不做覆盖", At: time.Now(),
		}
		return "kept-external-modification", c.Detail, c
	}

	curSHA, err := SHA256File(target)
	if err != nil {
		c := &Conflict{Path: s.Rel, AbsPath: target, Type: ConflictRollbackError, StepID: s.ID, Detail: err.Error(), At: time.Now()}
		return "rollback-error", fmt.Sprintf("计算目标哈希失败 %s：%v", s.Rel, err), c
	}

	// Unchanged since our step left it → safe to reverse.
	if curSHA == res.InstalledSHA {
		if res.Existed && res.BackupFile != "" {
			if rerr := e.restoreFromBackup(s); rerr != nil {
				c := &Conflict{Path: s.Rel, AbsPath: target, Type: ConflictRollbackError, StepID: s.ID, Detail: rerr.Error(), At: time.Now()}
				return "rollback-error", fmt.Sprintf("恢复 %s 失败：%v", s.Rel, rerr), c
			}
			return "restored-original", fmt.Sprintf("恢复覆盖前的原始字节与权限：%s（mode %04o）", s.Rel, res.OrigMode), nil
		}
		// Our own brand-new file, untouched afterwards → remove it.
		if err := os.Remove(target); err != nil {
			c := &Conflict{Path: s.Rel, AbsPath: target, Type: ConflictRollbackError, StepID: s.ID, Detail: err.Error(), At: time.Now()}
			return "rollback-error", fmt.Sprintf("删除新建文件 %s 失败：%v", s.Rel, err), c
		}
		return "deleted-new-file", "删除本次新建文件 " + s.Rel, nil
	}

	// The target was modified by another program after our write. We must
	// keep that modification and report the conflict instead of restoring
	// the backup over it.
	c := &Conflict{
		Path: s.Rel, AbsPath: target, Type: ConflictExternalModified, StepID: s.ID,
		ExpectedSHA: res.InstalledSHA, CurrentSHA: curSHA, At: time.Now(),
		Detail: fmt.Sprintf("检测到 %s 在安装写入后被其他程序修改（安装后哈希 %s…，当前哈希 %s…）；已保留当前修改，未用备份覆盖",
			s.Rel, shortSHA(res.InstalledSHA), shortSHA(curSHA)),
	}
	return "kept-external-modification", c.Detail, c
}

// restoreFromBackup atomically copies the backed-up bytes back and restores
// the original permission bits and modification time.
func (e *Engine) restoreFromBackup(s *Step) error {
	res := s.Result
	if res.BackupFile == "" {
		return errors.New("no backup artifact recorded")
	}
	data, err := os.ReadFile(res.BackupFile)
	if err != nil {
		return err
	}
	target := res.Path
	if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(target), ".wizard-restore-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)
	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	mode := os.FileMode(res.OrigMode)
	if mode == 0 {
		mode = 0o644
	}
	if err := tmp.Chmod(mode); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, target); err != nil {
		return err
	}
	if err := os.Chmod(target, mode); err != nil {
		return err
	}
	if !res.OrigModTime.IsZero() {
		_ = os.Chtimes(target, res.OrigModTime, res.OrigModTime)
	}
	restoredSHA, err := SHA256File(target)
	if err == nil {
		res.RestoredSHA = restoredSHA
	}
	return nil
}

func shortSHA(s string) string {
	if len(s) <= 12 {
		return s
	}
	return s[:12]
}

// Compare builds a file comparison view. mode:
//   - "plan":    planned payload (package source / inline content) vs current target
//   - "installed": bytes the step installed vs current target
//   - "backup":  backup bytes (original) vs current target
func (e *Engine) Compare(rel, mode string) (*CompareView, error) {
	if rel == "" {
		return nil, errors.New("compare requires rel")
	}
	if mode == "" {
		mode = "plan"
	}
	e.jmu.Lock()
	var step *Step
	for _, s := range e.journal.Steps {
		if s.Rel == rel && (s.Kind == KindWrite || s.Kind == KindBackup) {
			step = s
		}
	}
	e.jmu.Unlock()
	if step == nil {
		return nil, fmt.Errorf("计划中没有路径 %s", rel)
	}

	view := &CompareView{Rel: rel, Mode: mode}
	targetAbs, err := SafeJoin(e.root, rel)
	if err != nil {
		return nil, err
	}
	view.B = sideFromPath("目标当前文件", targetAbs)

	var leftBytes []byte
	leftLabel := ""
	switch mode {
	case "backup":
		bak := ""
		if step.Result != nil && step.Result.BackupFile != "" {
			bak = step.Result.BackupFile
		} else if bk := e.findBackupFor(step); bk != nil && bk.Result != nil {
			bak = bk.Result.BackupFile
		}
		if bak == "" {
			return nil, fmt.Errorf("路径 %s 没有可用备份", rel)
		}
		leftBytes, err = os.ReadFile(bak)
		if err != nil {
			return nil, err
		}
		leftLabel = "覆盖前备份（原始字节+权限）"
		view.A = sideFromBytes(leftLabel, leftBytes, 0)
		if m, err := ReadBackupMeta(step.Result.BackupMeta); err == nil {
			view.A.Mode = m.Mode
		}
	case "installed":
		leftBytes, err = e.stepPayload(step)
		if err != nil && step.Result != nil {
			// After the fact, inline/source may still resolve; fall back to
			// nothing but report the installed hash.
			view.A = CompareSide{Label: "安装写入的内容", Exists: true, SHA256: step.Result.InstalledSHA}
		} else {
			leftLabel = "安装写入的内容"
			view.A = sideFromBytes(leftLabel, leftBytes, step.Mode)
		}
	default: // plan
		leftBytes, err = e.stepPayload(step)
		if err != nil {
			return nil, fmt.Errorf("解析计划内容失败: %w", err)
		}
		leftLabel = "计划写入内容（安装包/配置模板）"
		view.A = sideFromBytes(leftLabel, leftBytes, step.Mode)
	}

	if leftBytes != nil {
		rightBytes := bSideBytes(view.B, targetAbs)
		view.Rows = LineDiff(leftBytes, rightBytes)
		view.Equal = view.A.SHA256 == view.B.SHA256 && view.B.Exists
		view.Binary = !IsText(leftBytes) || (view.B.Exists && !IsText(rightBytes))
	}
	return view, nil
}

func bSideBytes(side CompareSide, abs string) []byte {
	if !side.Exists {
		return nil
	}
	b, err := os.ReadFile(abs)
	if err != nil {
		return nil
	}
	return b
}

func sideFromPath(label, abs string) CompareSide {
	side := CompareSide{Label: label}
	info, err := os.Lstat(abs)
	if err != nil {
		return side
	}
	side.Exists = true
	side.Size = info.Size()
	side.Mode = uint32(info.Mode().Perm())
	if info.Mode().IsRegular() {
		if sum, err := SHA256File(abs); err == nil {
			side.SHA256 = sum
		}
		if b, err := os.ReadFile(abs); err == nil && IsText(b) && len(b) <= 256*1024 {
			side.Text = string(b)
		}
	}
	return side
}

func sideFromBytes(label string, b []byte, mode uint32) CompareSide {
	side := CompareSide{Label: label, Exists: true, Size: int64(len(b)), SHA256: SHA256Bytes(b), Mode: mode}
	if IsText(b) && len(b) <= 256*1024 {
		side.Text = string(b)
	}
	return side
}

// TreeNode is one entry in the post-install target tree.
type TreeNode struct {
	Path    string `json:"path"`
	Dir     bool   `json:"dir"`
	Size    int64  `json:"size"`
	Mode    uint32 `json:"mode"`
	ModTime string `json:"modTime"`
}

// Tree lists the installed target tree, excluding the private state dir.
func (e *Engine) Tree() ([]TreeNode, error) {
	var nodes []TreeNode
	err := filepath.WalkDir(e.root, func(p string, d os.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		rel, err := filepath.Rel(e.root, p)
		if err != nil {
			return nil
		}
		rel = filepath.ToSlash(rel)
		if rel == "." {
			return nil
		}
		if rel == StateDirName || stringsHasPrefix(rel, StateDirName+"/") {
			if d.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		info, err := d.Info()
		if err != nil {
			return nil
		}
		nodes = append(nodes, TreeNode{
			Path: rel, Dir: d.IsDir(), Size: info.Size(),
			Mode: uint32(info.Mode().Perm()), ModTime: info.ModTime().Format(time.RFC3339),
		})
		return nil
	})
	return nodes, err
}

func stringsHasPrefix(s, prefix string) bool {
	return len(s) >= len(prefix) && s[:len(prefix)] == prefix
}

// SeedDemo writes realistic "old version" files into the root so the plan
// view can demonstrate overwrite classification and backup accounting in a
// single browser session. It performs real file operations only under root
// and then rebuilds the plan so the new preexisting state is reflected.
func (e *Engine) SeedDemo() ([]string, *Plan, error) {
	if e.running.Load() {
		return nil, nil, ErrAlreadyRunning
	}
	seeds := []struct {
		rel, content string
		mode         uint32
	}{
		{"version.txt", "Intranet Desk 1.3.0 (旧版本)\n", 0o644},
		{"conf/intranet.conf", "# 内网桌面工作台配置（旧版本 1.3.0）\nAPP_NAME=内网桌面工作台\nSERVER=old-intranet.local\nPORT=9000\nENV=production-old\n", 0o644},
		{"bin/intranet-desk", "#!/bin/sh\n# 旧版启动器 1.3.0\necho 'Intranet Desk 1.3.0 (old)'\n", 0o755},
		{"assets/welcome.txt", "欢迎使用内网桌面工作台（旧版文案）\n", 0o644},
	}
	var done []string
	for _, sd := range seeds {
		abs, err := SafeJoin(e.root, sd.rel)
		if err != nil {
			return done, nil, err
		}
		if err := os.MkdirAll(filepath.Dir(abs), 0o755); err != nil {
			return done, nil, err
		}
		if err := os.WriteFile(abs, []byte(sd.content), os.FileMode(sd.mode)); err != nil {
			return done, nil, err
		}
		if err := os.Chmod(abs, os.FileMode(sd.mode)); err != nil {
			return done, nil, err
		}
		done = append(done, sd.rel)
	}
	plan, err := e.RebuildPlan()
	if err != nil {
		return done, nil, err
	}
	e.emit(Event{Type: "log", Message: "已预置旧版本现场并重新生成计划：" + fmt.Sprintf("%v", done)})
	return done, plan, nil
}

// ExternalDemoEdit simulates another program modifying a target file while an
// install is in progress. It writes directly to disk OUTSIDE the plan and
// journal (exactly like an external process), so rollback's hash comparison
// detects the divergence and preserves the modification. When rel is empty
// it targets the most recently completed write step.
func (e *Engine) ExternalDemoEdit(rel, content string) (map[string]any, error) {
	e.jmu.Lock()
	if rel == "" {
		for i := len(e.journal.Steps) - 1; i >= 0; i-- {
			s := e.journal.Steps[i]
			if s.Kind == KindWrite && s.Status == StepDone && s.Result != nil {
				rel = s.Rel
				break
			}
		}
	}
	e.jmu.Unlock()
	if rel == "" {
		return nil, errors.New("还没有已完成的写入步骤，无法模拟外部修改")
	}
	abs, err := SafeJoin(e.root, rel)
	if err != nil {
		return nil, err
	}
	if _, err := os.Lstat(abs); err != nil {
		return nil, fmt.Errorf("目标文件不存在: %s", rel)
	}
	if content == "" {
		content = fmt.Sprintf("# 模拟：该文件在安装写入后被其他程序修改\nEXTERNAL-MODIFIED-AT %s\n", time.Now().Format(time.RFC3339))
	}
	// Deliberately a direct write with no journal/backup involvement.
	if err := os.WriteFile(abs, []byte(content), 0o644); err != nil {
		return nil, err
	}
	sum, err := SHA256File(abs)
	if err != nil {
		return nil, err
	}
	e.emit(Event{Type: "external-edit", Message: fmt.Sprintf("模拟外部程序改写了 %s（当前哈希 %s…）", rel, shortSHA(sum))})
	return map[string]any{"rel": rel, "sha256": sum, "content": content}, nil
}

// Reset wipes the private state and, when a package is attached, rebuilds the
// plan from the current target state. It is used by the browser "重新演示".
func (e *Engine) Reset() (*Plan, error) {
	if !e.runMu.TryLock() {
		return nil, ErrAlreadyRunning
	}
	defer e.runMu.Unlock()
	e.running.Store(true)
	defer e.running.Store(false)

	e.jmu.Lock()
	if err := e.store.RemoveState(); err != nil {
		e.jmu.Unlock()
		return nil, err
	}
	store, err := OpenStore(e.root)
	if err != nil {
		e.jmu.Unlock()
		return nil, err
	}
	e.store = store
	j := e.newJournal()
	if err := store.SaveJournal(j); err != nil {
		e.jmu.Unlock()
		return nil, err
	}
	e.journal = j
	var plan *Plan
	if e.pkg != nil && e.pkgDir != "" {
		plan, err = BuildPlan(e.root, e.pkgDir, e.pkg)
		if err == nil {
			j.Steps = plan.Steps
			j.PlanDigest = PlanDigest(plan.Steps)
			j.PackageDir = e.pkgDir
			j.PackageName = e.pkg.Name
			j.PackageVersion = e.pkg.Version
			err = store.SaveJournal(j)
		}
		e.plan = plan
	} else {
		e.plan = planFromJournal(j)
	}
	e.jmu.Unlock()
	if err != nil {
		return nil, err
	}
	e.emit(Event{Type: "reset", Message: "会话日志已重置，计划已重新生成"})
	return e.PlanView(), nil
}
