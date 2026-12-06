package wiz

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"time"
)

// Config configures an Engine.
type Config struct {
	Root       string
	PackageArg string
	StepDelay  time.Duration
	CrashCode  int
}

// BackupMeta is the sidecar record for a backed-up original file.
type BackupMeta struct {
	RelPath string `json:"relPath"`
	Mode    uint32 `json:"mode"`
	Size    int64  `json:"size"`
	SHA256  string `json:"sha256"`
	At      string `json:"at"`
}

// stepResult carries filesystem facts gathered during a step for journaling.
type stepResult struct {
	Message      string
	PreExists    bool
	Created      bool
	PreMode      uint32
	PreSize      int64
	PreSHA       string
	InstalledSHA string
	BackupRel    string
	BackupMeta   string
}

// Engine owns the layout, journal and the current/recovered run.
type Engine struct {
	cfg Config
	L   *Layout
	jrn *Journal

	pkg    *PackageDTO
	pkgErr error

	// OnEvent, when set, is called after every durable journal append (used by
	// the HTTP SSE hub).
	OnEvent func(Event)

	// CrashFn simulates a hard process interruption; the default exits the
	// process with CrashCode. Tests may substitute a hook.
	CrashFn func(code int)

	mu        sync.Mutex
	cur       *Run
	recovered *Run
}

// NewEngine creates the engine, opens the journal and replays any unfinished
// run left by a previous process (or engine instance) on the same root.
func NewEngine(cfg Config) (*Engine, error) {
	if cfg.CrashCode == 0 {
		cfg.CrashCode = 77
	}
	l, err := NewLayout(cfg.Root)
	if err != nil {
		return nil, err
	}
	jrn, err := OpenJournal(l.Journal)
	if err != nil {
		return nil, fmt.Errorf("打开可恢复日志失败: %w", err)
	}
	e := &Engine{cfg: cfg, L: l, jrn: jrn}
	e.CrashFn = func(code int) { os.Exit(code) }
	e.pkg, e.pkgErr = LoadPackage(cfg.PackageArg)

	events, _ := ReadJournal(l.Journal)
	if rec := ReplayLastRun(events); rec != nil && !rec.Terminal {
		e.recovered = reconstructRun(rec)
	}
	return e, nil
}

func reconstructRun(rec *RecoveredRun) *Run {
	run := &Run{
		ID:        rec.RunID,
		Mode:      rec.Plan.Mode,
		Scenario:  rec.Plan.Scenario,
		Status:    RunInterrupted,
		Reason:    "检测到进程中断：日志记录到 " + lastDoneStep(rec.Steps) + "，已执行步骤不会重复覆盖",
		Plan:      rec.Plan,
		Conflicts: rec.Conflicts,
		StartedAt: time.Now(),
		Replayed:  true,
		mu:        &sync.RWMutex{},
		cancelCh:  make(chan struct{}),
		cancelOnce: &sync.Once{},
	}
	return run
}

func lastDoneStep(steps []*Action) string {
	last := "开始"
	for _, st := range steps {
		if st != nil && st.Status == StatusDone {
			last = st.ID
		}
	}
	return last
}

// Package returns the verified package descriptor.
func (e *Engine) Package() (*PackageDTO, error) {
	if e.pkgErr != nil {
		return nil, e.pkgErr
	}
	return e.pkg, nil
}

// State builds the snapshot served to browsers and CLI clients.
func (e *Engine) State() StateDTO {
	e.mu.Lock()
	cur := e.cur.Snapshot()
	rec := e.recovered.Snapshot()
	seq := e.jrn.Seq()
	e.mu.Unlock()
	return StateDTO{
		Root:       e.L.Root,
		Target:     e.L.Target,
		StateDir:   e.L.State,
		Package:    e.pkg,
		Current:    cur,
		Recovered:  rec,
		JournalSeq: seq,
		Time:       time.Now().Format(time.RFC3339),
	}
}

// PackagePreview builds the package plan plus disk preview without executing.
func (e *Engine) PackagePreview() (*PackageDTO, *Plan, *DiskInfo, error) {
	pkg, err := e.Package()
	if err != nil {
		return nil, nil, nil, err
	}
	plan, err := BuildPackagePlan(pkg, e.L, time.Now())
	if err != nil {
		return pkg, nil, nil, err
	}
	return pkg, plan, PlanDisk(e.L, plan), nil
}

// ScenarioPreview builds a scenario plan plus disk preview without executing.
func (e *Engine) ScenarioPreview(name string) (*Plan, *DiskInfo, error) {
	plan, err := BuildScenarioPlan(name, time.Now())
	if err != nil {
		return nil, nil, err
	}
	return plan, PlanDisk(e.L, plan), nil
}

// StartRun validates the request, persists the plan and starts execution.
func (e *Engine) StartRun(req StartRequest) (*Run, error) {
	if req.Mode == "" {
		req.Mode = "package"
	}
	e.mu.Lock()
	if e.cur != nil && e.cur.StatusNow() == RunRunning {
		e.mu.Unlock()
		return nil, errors.New("已有安装任务正在进行")
	}
	// A fresh explicit run supersedes any recovered banner; the journal keeps
	// the old run as history and replay always targets the newest plan.
	e.recovered = nil

	now := time.Now()
	var plan *Plan
	switch req.Mode {
	case "package":
		pkg, err := e.Package()
		if err != nil {
			e.mu.Unlock()
			return nil, err
		}
		if req.Seed {
			if err := ApplySeed(e.L, "package"); err != nil {
				e.mu.Unlock()
				return nil, err
			}
		}
		plan, err = BuildPackagePlan(pkg, e.L, now)
		if err != nil {
			e.mu.Unlock()
			return nil, err
		}
	case "scenario":
		if req.Scenario == "" {
			e.mu.Unlock()
			return nil, errors.New("scenario 模式必须指定 scenario")
		}
		if req.Seed {
			if err := ApplySeed(e.L, req.Scenario); err != nil {
				e.mu.Unlock()
				return nil, err
			}
		}
		var err error
		plan, err = BuildScenarioPlan(req.Scenario, now)
		if err != nil {
			e.mu.Unlock()
			return nil, err
		}
	default:
		e.mu.Unlock()
		return nil, fmt.Errorf("未知运行模式 %q", req.Mode)
	}

	if req.FailStepID != "" {
		if st := findStep(plan, req.FailStepID); st != nil {
			st.Fault = &Fault{StepID: st.ID, When: "before", Code: "INJECTED_FAILURE"}
		}
	}
	run := NewRun(newRunID(), req.Mode, req.Scenario, plan)
	if req.CrashAfterStep != "" {
		run.CrashAfter = req.CrashAfterStep
	}
	if req.InterruptAfterStep != "" {
		run.InterruptAfter = req.InterruptAfterStep
	}
	e.cur = run
	e.mu.Unlock()

	e.log(run, EvRunStart, "", map[string]any{
		"mode": run.Mode, "scenario": run.Scenario,
		"crashAfterStep": run.CrashAfter, "interruptAfterStep": run.InterruptAfter,
	})
	e.log(run, EvPlan, "", plan)
	go e.execute(run)
	return run.Snapshot(), nil
}

// Cancel requests cooperative cancellation; compensation runs in the executor.
func (e *Engine) Cancel() error {
	e.mu.Lock()
	run := e.cur
	e.mu.Unlock()
	if run == nil {
		return errors.New("当前没有运行中的安装")
	}
	if run.StatusNow() != RunRunning {
		return nil
	}
	run.Cancel()
	e.log(run, EvCancel, "", map[string]any{"at": time.Now().Format(time.RFC3339)})
	return nil
}

// Resume continues or compensates a run reconstructed from the journal.
func (e *Engine) Resume(req ResumeRequest) (*Run, error) {
	e.mu.Lock()
	run := e.cur
	if run == nil && e.recovered != nil {
		run = e.recovered
		e.cur = run
		e.recovered = nil
	}
	e.mu.Unlock()
	if run == nil {
		return nil, errors.New("没有可恢复的运行记录")
	}
	status := run.StatusNow()
	action := req.Action
	if action == "" {
		action = "continue"
	}
	switch status {
	case RunRolledBack, RunRollbackConflict:
		// Already compensated; idempotent.
		return run.Snapshot(), nil
	case RunCompleted:
		if action != "rollback" {
			return run.Snapshot(), nil
		}
		// The install finished, but the abstract counterexample sequence
		// tampers a file afterwards and then asks to cancel/undo: compensate
		// the completed run using its journaled backups and hashes.
		e.log(run, EvResume, "", map[string]any{"action": "rollback", "at": time.Now().Format(time.RFC3339)})
		go e.compensate(run, "安装后发生外部修改，用户请求取消/撤销，按日志反序恢复")
		return run.Snapshot(), nil
	case RunRunning:
		return nil, errors.New("安装仍在进行，请先调用 cancel")
	}
	// Interrupted: continue from the journal or compensate.
	e.log(run, EvResume, "", map[string]any{"action": action, "at": time.Now().Format(time.RFC3339)})
	if action == "rollback" {
		go e.compensate(run, "进程重启后按可恢复日志执行反序补偿（用户选择回滚）")
	} else {
		run.SetStatus(RunRunning, "")
		go e.execute(run)
	}
	return run.Snapshot(), nil
}

// RestartEngine simulates a process restart in-process: drop live state and
// reconstruct the interrupted run purely from the journal.
func (e *Engine) RestartEngine() (StateDTO, error) {
	e.mu.Lock()
	if e.cur != nil && e.cur.StatusNow() == RunRunning {
		e.mu.Unlock()
		return StateDTO{}, errors.New("安装仍在进行，不能重启引擎")
	}
	e.cur = nil
	e.recovered = nil
	e.mu.Unlock()

	events, err := ReadJournal(e.L.Journal)
	if err != nil {
		return StateDTO{}, err
	}
	if rec := ReplayLastRun(events); rec != nil && !rec.Terminal {
		e.mu.Lock()
		e.recovered = reconstructRun(rec)
		e.mu.Unlock()
		e.log(reconstructRun(rec), EvEngineRestart, "", map[string]any{"note": "引擎从 journal.jsonl 重新加载"})
	}
	return e.State(), nil
}

// Reset wipes the designated root tree and optionally seeds a demo state.
func (e *Engine) Reset(seed string) (StateDTO, error) {
	e.mu.Lock()
	if e.cur != nil && e.cur.StatusNow() == RunRunning {
		e.mu.Unlock()
		return StateDTO{}, errors.New("安装进行中，请先取消或等待结束")
	}
	jrn := e.jrn
	e.jrn = nil
	e.cur = nil
	e.recovered = nil
	e.mu.Unlock()

	if jrn != nil {
		_ = jrn.Close()
	}
	entries, err := os.ReadDir(e.L.Root)
	if err != nil && !os.IsNotExist(err) {
		return StateDTO{}, err
	}
	for _, en := range entries {
		if err := os.RemoveAll(filepath.Join(e.L.Root, en.Name())); err != nil {
			return StateDTO{}, fmt.Errorf("清理临时目录失败: %w", err)
		}
	}
	if err := os.MkdirAll(e.L.Target, 0o755); err != nil {
		return StateDTO{}, err
	}
	if err := os.MkdirAll(e.L.State, 0o755); err != nil {
		return StateDTO{}, err
	}
	if err := os.MkdirAll(e.L.Backups, 0o755); err != nil {
		return StateDTO{}, err
	}
	j2, err := OpenJournal(e.L.Journal)
	if err != nil {
		return StateDTO{}, err
	}
	e.mu.Lock()
	e.jrn = j2
	e.mu.Unlock()

	if seed != "" && seed != "empty" {
		if err := ApplySeed(e.L, seed); err != nil {
			return StateDTO{}, err
		}
	}
	return e.State(), nil
}

// ExternalModify writes a target file directly, exactly as another process
// would. It deliberately bypasses step execution and is recorded in the journal.
func (e *Engine) ExternalModify(req ExternalModifyRequest) (map[string]any, error) {
	rel := req.RelPath
	run := e.currentRun()
	stepID := req.StepID
	if run != nil {
		if stepID == "" && rel != "" {
			for _, st := range run.Plan.Steps {
				if st != nil && st.RelPath == rel {
					stepID = st.ID
					break
				}
			}
		}
		if stepID != "" && rel == "" {
			if st := findStep(run.Plan, stepID); st != nil {
				rel = st.RelPath
			}
		}
	}
	if rel == "" {
		return nil, errors.New("externalModify 需要 relPath 或可解析的 stepId")
	}
	abs, err := e.L.TargetJoin(rel)
	if err != nil {
		return nil, err
	}
	mode := os.FileMode(0o644)
	if info, err := os.Lstat(abs); err == nil {
		mode = info.Mode().Perm()
	}
	if err := os.WriteFile(abs, []byte(req.Content), mode); err != nil {
		return nil, fmt.Errorf("外部修改写入失败: %w", err)
	}
	sum := sha256Bytes([]byte(req.Content))
	runID := ""
	if run != nil {
		runID = run.ID
	}
	e.logID(runID, EvExternalModify, stepID, map[string]any{
		"relPath": rel, "sha256": sum, "size": len(req.Content),
		"note": "模拟其他程序在安装期间改写目标文件",
	})
	return map[string]any{"relPath": rel, "stepId": stepID, "sha256": sum, "size": len(req.Content)}, nil
}

// Compare builds the three-side comparison view for a step.
func (e *Engine) Compare(runID, stepID string) (*CompareView, error) {
	run := e.findRun(runID)
	if run == nil {
		return nil, errors.New("找不到运行记录")
	}
	rs := run.Snapshot()
	var st *Action
	for _, s := range rs.Plan.Steps {
		if s.ID == stepID {
			st = s
			break
		}
	}
	if st == nil {
		return nil, fmt.Errorf("找不到步骤 %s", stepID)
	}
	v := &CompareView{RunID: rs.ID, Step: st}
	if len(st.Content) > 0 {
		v.Installed = sideFromBytes(st.Content, st.InstalledSHA, st.Mode)
		if v.Installed.SHA256 == "" {
			v.Installed.SHA256 = sha256Bytes(st.Content)
		}
	}
	if st.BackupRel != "" {
		if p, err := e.L.StateJoin(st.BackupRel); err == nil {
			if b, err := os.ReadFile(p); err == nil {
				v.Backup = sideFromBytes(b, st.PreSHA, st.PreMode)
			}
		}
	}
	if st.RelPath != "" {
		if abs, err := e.L.TargetJoin(st.RelPath); err == nil {
			b, err := os.ReadFile(abs)
			switch {
			case err == nil:
				mode := uint32(0)
				if info, ierr := os.Lstat(abs); ierr == nil {
					mode = uint32(info.Mode().Perm())
				}
				v.Current = sideFromBytes(b, "", mode)
				if h, _, herr := hashFile(abs); herr == nil {
					v.Current.SHA256 = h
				}
			case os.IsNotExist(err):
				v.Current = &FileSide{Exists: false}
			}
		}
	}
	if st.Conflict != nil {
		c := *st.Conflict
		v.Conflict = &c
	}
	return v, nil
}

// JournalTail returns the last limit journal events.
func (e *Engine) JournalTail(limit int) ([]Event, error) {
	if limit <= 0 || limit > 1000 {
		limit = 200
	}
	events, err := ReadJournal(e.L.Journal)
	if err != nil {
		return nil, err
	}
	if len(events) > limit {
		events = events[len(events)-limit:]
	}
	return events, nil
}

func sideFromBytes(b []byte, sha string, mode uint32) *FileSide {
	const cap = 200 * 1024
	f := &FileSide{Exists: true, SHA256: sha, Size: int64(len(b)), Mode: modeString(mode)}
	if len(b) > cap {
		f.Text = string(b[:cap])
		f.Truncated = true
	} else {
		f.Text = string(b)
	}
	return f
}

func (e *Engine) currentRun() *Run {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.cur != nil {
		return e.cur
	}
	return e.recovered
}

func (e *Engine) findRun(runID string) *Run {
	e.mu.Lock()
	defer e.mu.Unlock()
	if runID == "" {
		if e.cur != nil {
			return e.cur
		}
		return e.recovered
	}
	if e.cur != nil && e.cur.ID == runID {
		return e.cur
	}
	if e.recovered != nil && e.recovered.ID == runID {
		return e.recovered
	}
	return e.cur
}

func (e *Engine) log(run *Run, typ, stepID string, data any) Event {
	return e.logID(run.ID, typ, stepID, data)
}

func (e *Engine) logID(runID, typ, stepID string, data any) Event {
	ev, err := e.jrn.Append(runID, typ, stepID, data)
	if err != nil {
		// Logging failure must not silently fake success; surface via callback
		// and stderr. The step result itself is still committed by callers.
		fmt.Fprintf(os.Stderr, "journal append failed: %v\n", err)
	}
	if e.OnEvent != nil {
		e.OnEvent(ev)
	}
	return ev
}

func findStep(plan *Plan, id string) *Action {
	if plan == nil {
		return nil
	}
	for _, st := range plan.Steps {
		if st != nil && st.ID == id {
			return st
		}
	}
	return nil
}
