package wiz

import (
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"time"
)

// execute runs a plan to completion, honoring cancellation and the per-step
// delay. Every state transition is journaled; on any failure or cancel it
// invokes reverse compensation. Steps already marked done (journal replay
// after restart) are skipped without re-execution.
func (e *Engine) execute(run *Run) {
	defer func() {
		if rec := recover(); rec != nil {
			e.log(run, EvStepFailed, "", map[string]any{"panic": fmt.Sprint(rec)})
			e.compensate(run, "引擎内部异常，触发反序恢复: "+fmt.Sprint(rec))
		}
	}()

	for _, st := range run.Plan.Steps {
		if run.Canceled() {
			e.compensate(run, "用户取消安装")
			return
		}
		if e.cfg.StepDelay > 0 {
			select {
			case <-run.CancelCh():
				e.compensate(run, "用户取消安装")
				return
			case <-time.After(e.cfg.StepDelay):
			}
		}
		if run.Canceled() {
			e.compensate(run, "用户取消安装")
			return
		}
		if st.Status == StatusDone {
			// Recovered run: this step was durable before interruption.
			e.log(run, EvResumeSkip, st.ID, map[string]any{
				"message": "该步骤在中断前已完成并落日志，按日志跳过，不重复执行、不重复覆盖",
			})
			continue
		}

		// Controllable failure point attached to any chosen step.
		if st.Fault != nil {
			cp := e.commitStatus(run, st.ID, StatusRunning, "")
			e.log(run, EvStepStart, st.ID, cp)
			err := fmt.Errorf("可控失败点触发：%s（故障码 %s）", st.Title, st.Fault.Code)
			e.failAndCompensate(run, st, err)
			return
		}

		cp := e.commitStatus(run, st.ID, StatusRunning, "")
		e.log(run, EvStepStart, st.ID, cp)

		res, err := e.execStep(run, st)
		if err != nil {
			e.failAndCompensate(run, st, err)
			return
		}
		committed := e.commitDone(run, st.ID, res)
		e.log(run, EvStepDone, st.ID, committed)

		if run.CrashAfter == st.ID {
			// The step-done record above was fsynced. Simulate a hard process
			// kill: no rollback, no terminal event. The next process replays it.
			if e.CrashFn != nil {
				e.CrashFn(e.cfg.CrashCode)
			} else {
				os.Exit(e.cfg.CrashCode)
			}
			return
		}
		if run.InterruptAfter == st.ID {
			run.SetStatus(RunInterrupted, "已在步骤 "+st.ID+" 后模拟进程中断；日志已保存，可重启后恢复")
			return
		}
	}

	run.SetStatus(RunCompleted, "全部步骤完成")
	e.log(run, EvTerminal, "", map[string]any{"status": RunCompleted})
}

func (e *Engine) failAndCompensate(run *Run, st *Action, err error) {
	cp := e.commitStatus(run, st.ID, StatusFailed, err.Error())
	e.log(run, EvStepFailed, st.ID, cp)
	e.compensate(run, fmt.Sprintf("步骤 %s 写入失败：%s", st.ID, err.Error()))
}

// compensate undoes every completed step in reverse order. Conflicts from
// external modifications are collected and never overwritten by backups.
func (e *Engine) compensate(run *Run, reason string) {
	e.log(run, EvRollbackStart, "", map[string]any{"reason": reason})

	steps := run.Plan.Steps
	for i := len(steps) - 1; i >= 0; i-- {
		st := steps[i]
		if st == nil || st.Status != StatusDone {
			continue
		}
		rb, conflict := e.undoStep(run, st)

		run.mu.Lock()
		st.Rollback = rb
		if conflict != nil {
			c := *conflict
			st.Conflict = &c
			run.Conflicts = append(run.Conflicts, c)
		}
		cp := *st
		if st.Conflict != nil {
			c := *st.Conflict
			cp.Conflict = &c
		}
		run.mu.Unlock()

		e.log(run, EvStepRollback, st.ID, map[string]any{"step": &cp, "rollback": rb})
		if conflict != nil {
			e.log(run, EvConflict, st.ID, conflict)
		}
	}

	status := RunRolledBack
	run.mu.RLock()
	nConflicts := len(run.Conflicts)
	run.mu.RUnlock()
	if nConflicts > 0 {
		status = RunRollbackConflict
	}
	run.SetStatus(status, reason)
	e.log(run, EvTerminal, "", map[string]any{
		"status":    status,
		"conflicts": nConflicts,
		"reason":    reason,
	})
}

// commitStatus updates a step status under the run lock and returns a copy for
// journaling.
func (e *Engine) commitStatus(run *Run, id string, status StepStatus, msg string) *Action {
	run.mu.Lock()
	defer run.mu.Unlock()
	st := findStep(run.Plan, id)
	if st == nil {
		return nil
	}
	st.Status = status
	if msg != "" {
		st.Message = msg
	}
	cp := *st
	return &cp
}

// commitDone applies the gathered filesystem facts and marks the step done.
func (e *Engine) commitDone(run *Run, id string, res stepResult) *Action {
	run.mu.Lock()
	defer run.mu.Unlock()
	st := findStep(run.Plan, id)
	if st == nil {
		return nil
	}
	st.Status = StatusDone
	st.Message = res.Message
	st.PreExists = res.PreExists
	st.Created = res.Created
	if res.PreMode != 0 {
		st.PreMode = res.PreMode
	}
	st.PreSize = res.PreSize
	st.PreSHA = res.PreSHA
	st.InstalledSHA = res.InstalledSHA
	st.BackupRel = res.BackupRel
	st.BackupMeta = res.BackupMeta
	cp := *st
	return &cp
}

func (e *Engine) execStep(run *Run, st *Action) (stepResult, error) {
	switch st.Kind {
	case KindMkdir:
		return e.opMkdir(st)
	case KindBackup:
		return e.opBackup(run, st)
	case KindFailPoint:
		// The abstract "fail" action is a real step that deterministically
		// fails; prior real steps are compensated by the reverse rollback.
		return stepResult{}, fmt.Errorf("%s", st.Title)
	case KindWriteNew, KindOverwrite, KindConfig:
		return e.opWrite(run, st)
	default:
		return stepResult{}, fmt.Errorf("未知步骤类型: %s", st.Kind)
	}
}

func (e *Engine) opMkdir(st *Action) (stepResult, error) {
	abs, err := e.L.TargetJoin(st.RelPath)
	if err != nil {
		return stepResult{}, err
	}
	info, err := os.Lstat(abs)
	if err == nil {
		if !info.IsDir() {
			return stepResult{}, fmt.Errorf("目标路径已存在且不是目录: %s", st.RelPath)
		}
		return stepResult{
			Message:   "目录已存在，安装程序保留它（回滚不会删除）",
			PreExists: true,
			PreMode:   uint32(info.Mode().Perm()),
		}, nil
	}
	if !os.IsNotExist(err) {
		return stepResult{}, err
	}
	if err := os.MkdirAll(abs, 0o755); err != nil {
		return stepResult{}, fmt.Errorf("创建目录 %s 失败: %w", st.RelPath, err)
	}
	info, _ = os.Lstat(abs)
	mode := uint32(0o755)
	if info != nil {
		mode = uint32(info.Mode().Perm())
	}
	return stepResult{Message: "已创建新目录 " + st.RelPath, Created: true, PreMode: mode}, nil
}

func (e *Engine) opBackup(run *Run, st *Action) (stepResult, error) {
	src, err := e.L.TargetJoin(st.RelPath)
	if err != nil {
		return stepResult{}, err
	}
	info, err := os.Lstat(src)
	if err != nil {
		return stepResult{}, fmt.Errorf("备份源不存在 %s: %w", st.RelPath, err)
	}
	if !info.Mode().IsRegular() {
		return stepResult{}, fmt.Errorf("备份源不是普通文件: %s", st.RelPath)
	}
	data, err := os.ReadFile(src)
	if err != nil {
		return stepResult{}, err
	}
	mode := info.Mode().Perm()
	binRel, metaRel, err := e.writeBackup(run.ID, st.ID, st.RelPath, data, mode)
	if err != nil {
		return stepResult{}, err
	}
	return stepResult{
		Message:   fmt.Sprintf("已备份 %s 原字节（%d 字节，权限 %s）", st.RelPath, len(data), modeString(uint32(mode))),
		PreExists: true,
		PreMode:   uint32(mode),
		PreSize:   info.Size(),
		PreSHA:    sha256Bytes(data),
		BackupRel: binRel,
		BackupMeta: metaRel,
	}, nil
}

func (e *Engine) opWrite(run *Run, st *Action) (stepResult, error) {
	abs, err := e.L.TargetJoin(st.RelPath)
	if err != nil {
		return stepResult{}, err
	}
	res := stepResult{}
	info, err := os.Lstat(abs)
	existed := err == nil
	if existed {
		if !info.Mode().IsRegular() {
			return stepResult{}, fmt.Errorf("目标路径已存在且不是普通文件: %s", st.RelPath)
		}
		pre, err := os.ReadFile(abs)
		if err != nil {
			return stepResult{}, err
		}
		res.PreExists = true
		res.PreMode = uint32(info.Mode().Perm())
		res.PreSize = info.Size()
		res.PreSHA = sha256Bytes(pre)
		if st.BackupRel == "" {
			binRel, metaRel, err := e.writeBackup(run.ID, st.ID, st.RelPath, pre, info.Mode().Perm())
			if err != nil {
				return stepResult{}, fmt.Errorf("写入覆盖备份失败: %w", err)
			}
			res.BackupRel = binRel
			res.BackupMeta = metaRel
		} else {
			res.BackupRel = st.BackupRel
			res.BackupMeta = st.BackupMeta
		}
	} else if !os.IsNotExist(err) {
		return stepResult{}, err
	}

	wantMode := os.FileMode(st.Mode)
	if wantMode == 0 {
		wantMode = 0o644
	}
	if existed {
		// Keep the original permission bits on the replaced file.
		wantMode = os.FileMode(res.PreMode)
	}
	if err := atomicWriteFile(abs, st.Content, wantMode); err != nil {
		return stepResult{}, fmt.Errorf("写入 %s 失败: %w", st.RelPath, err)
	}
	res.InstalledSHA = sha256Bytes(st.Content)
	res.Created = !existed
	if existed {
		res.Message = fmt.Sprintf("已覆盖 %s：原 %d 字节与权限 %s 已备份", st.RelPath, res.PreSize, modeString(res.PreMode))
	} else {
		res.Message = fmt.Sprintf("已新建 %s（%d 字节，权限 %s）", st.RelPath, len(st.Content), modeString(uint32(wantMode)))
	}
	return res, nil
}

// writeBackup stores original bytes plus a sidecar metadata record under the
// run's backup directory. Returns paths relative to the state dir.
func (e *Engine) writeBackup(runID, stepID, relPath string, data []byte, mode os.FileMode) (string, string, error) {
	dir, err := e.L.BackupRunDir(runID)
	if err != nil {
		return "", "", err
	}
	name := sanitizeToken(stepID) + "-" + sanitizeToken(filepath.Base(relPath))
	binAbs := filepath.Join(dir, name+".bin")
	metaAbs := filepath.Join(dir, name+".meta.json")
	if err := os.WriteFile(binAbs, data, 0o600); err != nil {
		return "", "", err
	}
	meta := BackupMeta{
		RelPath: relPath,
		Mode:    uint32(mode.Perm()),
		Size:    int64(len(data)),
		SHA256:  sha256Bytes(data),
		At:      time.Now().Format(time.RFC3339Nano),
	}
	mb, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return "", "", err
	}
	if err := os.WriteFile(metaAbs, mb, 0o600); err != nil {
		return "", "", err
	}
	return e.L.RelToState(binAbs), e.L.RelToState(metaAbs), nil
}

// undoStep reverses one completed step. It returns the rollback outcome token
// and a non-nil Conflict when an external modification blocks safe restoration.
func (e *Engine) undoStep(run *Run, st *Action) (string, *Conflict) {
	switch st.Kind {
	case KindMkdir:
		if st.PreExists || !st.Created {
			return "skipped-preexisting", nil
		}
		abs, err := e.L.TargetJoin(st.RelPath)
		if err != nil {
			c := newConflict(st, "path-error", "回滚时路径解析失败: "+err.Error(), "", 0)
			return "kept-conflict", &c
		}
		if err := os.Remove(abs); err != nil {
			if os.IsNotExist(err) {
				return "removed", nil
			}
			c := newConflict(st, "directory-not-empty",
				"本次新建目录无法删除（可能含其他程序新增的文件），已保留目录: "+err.Error(), "", 0)
			return "kept-conflict", &c
		}
		return "removed", nil

	case KindBackup:
		// The explicit backup action only created state artifacts; remove them.
		if st.BackupRel != "" {
			if p, err := e.L.StateJoin(st.BackupRel); err == nil {
				_ = os.Remove(p)
			}
		}
		if st.BackupMeta != "" {
			if p, err := e.L.StateJoin(st.BackupMeta); err == nil {
				_ = os.Remove(p)
			}
		}
		return "backup-removed", nil

	case KindOverwrite, KindWriteNew, KindConfig:
		return e.undoFile(st)
	}
	return "unknown", nil
}

func (e *Engine) undoFile(st *Action) (string, *Conflict) {
	abs, err := e.L.TargetJoin(st.RelPath)
	if err != nil {
		c := newConflict(st, "path-error", "回滚时路径解析失败: "+err.Error(), "", 0)
		return "kept-conflict", &c
	}

	curData, readErr := os.ReadFile(abs)
	if readErr != nil {
		if os.IsNotExist(readErr) {
			// Target vanished: for an overwrite we can safely restore the backup.
			if st.PreExists && st.BackupRel != "" {
				if err := e.restoreBackup(st); err == nil {
					return "restored", nil
				}
				c := newConflict(st, "restore-failed", "目标缺失且备份恢复失败: "+err.Error(), "", 0)
				return "kept-conflict", &c
			}
			return "removed-missing", nil
		}
		c := newConflict(st, "read-failed", "回滚前读取目标失败: "+readErr.Error(), "", 0)
		return "kept-conflict", &c
	}

	curSHA := sha256Bytes(curData)

	// Overwrite / generated-over-existing path: a backup of the original exists.
	if st.PreExists && st.BackupRel != "" {
		switch {
		case st.InstalledSHA != "" && curSHA == st.InstalledSHA:
			// File is exactly what the installer wrote: safe to restore original.
			if err := e.restoreBackup(st); err != nil {
				c := newConflict(st, "restore-failed", "备份恢复失败: "+err.Error(), curSHA, int64(len(curData)))
				return "kept-conflict", &c
			}
			return "restored", nil
		case curSHA == st.PreSHA:
			// Someone already restored the original bytes; only re-apply mode.
			if st.PreMode != 0 {
				_ = os.Chmod(abs, os.FileMode(st.PreMode))
			}
			return "already-original", nil
		default:
			// The target differs from both the installed bytes and the backup:
			// another program modified it. Keep that modification; never
			// overwrite it with the backup.
			c := newConflict(st, "external-modified-before-rollback",
				"回滚前检测到目标文件被其他程序修改：当前字节既不是安装写入版本，也不是覆盖前备份。已保留该修改并列出冲突，未用备份压回。",
				curSHA, int64(len(curData)))
			c.BackupSHA = st.PreSHA
			c.InstalledSHA = st.InstalledSHA
			return "kept-conflict", &c
		}
	}

	// Newly created file (no original backup).
	if st.InstalledSHA != "" && curSHA == st.InstalledSHA {
		if err := os.Remove(abs); err == nil || os.IsNotExist(err) {
			return "removed", nil
		}
	}
	c := newConflict(st, "external-modified-new-file",
		"安装后新建的文件被其他程序改写：回滚保留当前修改，不删除该文件。",
		curSHA, int64(len(curData)))
	c.InstalledSHA = st.InstalledSHA
	return "kept-conflict", &c
}

// restoreBackup copies the backed-up original bytes back and restores mode bits,
// verifying the hash afterwards.
func (e *Engine) restoreBackup(st *Action) error {
	bp, err := e.L.StateJoin(st.BackupRel)
	if err != nil {
		return err
	}
	data, err := os.ReadFile(bp)
	if err != nil {
		return err
	}
	if st.PreSHA != "" && sha256Bytes(data) != st.PreSHA {
		return fmt.Errorf("备份内容 sha256 与记录不符")
	}
	mode := os.FileMode(st.PreMode)
	if mode == 0 {
		mode = 0o644
	}
	abs, err := e.L.TargetJoin(st.RelPath)
	if err != nil {
		return err
	}
	if err := atomicWriteFile(abs, data, mode); err != nil {
		return err
	}
	h, _, err := hashFile(abs)
	if err != nil {
		return err
	}
	if st.PreSHA != "" && h != st.PreSHA {
		return fmt.Errorf("恢复后字节校验失败")
	}
	return nil
}

func newConflict(st *Action, reason, detail, curSHA string, curSize int64) Conflict {
	return Conflict{
		Path:        st.RelPath,
		StepID:      st.ID,
		Reason:      reason,
		Detail:      detail,
		CurrentSHA:  curSHA,
		CurrentSize: curSize,
		Preserved:   true,
		At:          time.Now().Format(time.RFC3339Nano),
	}
}
