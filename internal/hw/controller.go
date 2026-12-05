// Package hw implements the simulated OTP device and the write-session state
// machine. The JSON image file is the single source of truth: every write is
// persisted before the session advances, and every read (including after a
// fault) reloads the file instead of trusting an in-memory shadow image.
package hw

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"time"

	"otpwriter/internal/model"
	"otpwriter/internal/plan"
)

// Session statuses.
const (
	SessionReady     = "ready"     // confirmed, no step executed yet
	SessionRunning   = "running"   // paused between steps
	SessionFaulted   = "faulted"   // simulated interruption or safety stop
	SessionCompleted = "completed" // commit bit burned
	SessionAborted   = "aborted"   // operator discarded the session
	SessionStale     = "stale"     // server restarted mid-session; replan required
)

// Fault modes. The fault is evaluated when the session reaches Fault.StepIndex.
const (
	FaultBeforeStep  = "before-step"  // stop before the step; no bits written
	FaultAfterStep   = "after-step"   // execute the step fully, then stop
	FaultPartialStep = "partial-step" // burn about half the bits, then stop
)

// Fault is an operator-armed interruption point.
type Fault struct {
	StepIndex int    `json:"stepIndex"`
	Mode      string `json:"mode"`
}

// LogEntry records an externally visible action.
type LogEntry struct {
	At      string `json:"at"`
	Kind    string `json:"kind"`
	Message string `json:"message"`
	Writes  int    `json:"writes"`
}

// Session is persisted to disk so a restart can show exactly what happened.
type Session struct {
	ID              string      `json:"id"`
	PlanID          string      `json:"planId"`
	ConfirmedDigest string      `json:"confirmedDigest"`
	Target          plan.Target `json:"target"`
	SelectedBank    int         `json:"selectedBank"`
	Steps           []plan.Step `json:"steps"`
	NextStep        int         `json:"nextStep"`
	Status          string      `json:"status"`
	Verified        bool        `json:"verified"`
	Digest          string      `json:"digest"`
	Fault           *Fault      `json:"fault,omitempty"`
	FaultAt         string      `json:"faultAt,omitempty"`
	WriteActions    int         `json:"writeActions"`
	Epoch           int64       `json:"epoch"`
	NeedsRePlan     bool        `json:"needsRePlan"`
	Logs            []LogEntry  `json:"logs"`
}

// Controller serializes access to the image and session files.
type Controller struct {
	mu        sync.Mutex
	imagePath string
	stateDir  string
	epoch     int64
	session   *Session
	last      *Session
	previews  map[string]plan.Request
}

// NewController creates a controller rooted at a device image path and a state
// directory. The state directory holds session.json and last-session.json.
func NewController(imagePath, stateDir string) (*Controller, error) {
	if err := os.MkdirAll(stateDir, 0o755); err != nil {
		return nil, fmt.Errorf("create state dir: %w", err)
	}
	c := &Controller{
		imagePath: imagePath,
		stateDir:  stateDir,
		epoch:     time.Now().UnixNano() ^ int64(randUint32()),
		previews:  map[string]plan.Request{},
	}
	if err := c.loadSessions(); err != nil {
		return nil, err
	}
	return c, nil
}

func randUint32() uint32 {
	var b [4]byte
	if _, err := rand.Read(b[:]); err != nil {
		return uint32(time.Now().UnixNano())
	}
	return uint32(b[0])<<24 | uint32(b[1])<<16 | uint32(b[2])<<8 | uint32(b[3])
}

func (c *Controller) sessionFile() string { return filepath.Join(c.stateDir, "session.json") }
func (c *Controller) lastFile() string    { return filepath.Join(c.stateDir, "last-session.json") }

func (c *Controller) loadSessions() error {
	raw, err := os.ReadFile(c.sessionFile())
	if errors.Is(err, os.ErrNotExist) {
		raw = nil
	} else if err != nil {
		return fmt.Errorf("read session: %w", err)
	}
	if len(raw) > 0 {
		var s Session
		if err := json.Unmarshal(raw, &s); err != nil {
			return fmt.Errorf("parse session: %w", err)
		}
		// A session created by a previous process must not silently resume with
		// stale compatibility decisions. It stays visible but requires
		// replanning from the current image.
		if s.Epoch != c.epoch && (s.Status == SessionReady || s.Status == SessionRunning) {
			s.Status = SessionStale
			s.NeedsRePlan = true
			s.Logs = append(s.Logs, LogEntry{
				At:      now(),
				Kind:    "restart",
				Message: "进程重启：会话暂停，必须基于当前设备图像重新规划后才能继续",
			})
			if err := c.saveSession(&s); err != nil {
				return err
			}
		}
		c.session = &s
	}
	raw, err = os.ReadFile(c.lastFile())
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return fmt.Errorf("read last session: %w", err)
	}
	var last Session
	if err := json.Unmarshal(raw, &last); err != nil {
		return fmt.Errorf("parse last session: %w", err)
	}
	c.last = &last
	return nil
}

func (c *Controller) saveSession(s *Session) error {
	out, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	return writeAtomic(c.sessionFile(), append(out, '\n'))
}

func (c *Controller) saveLast(s *Session) error {
	out, err := json.MarshalIndent(s, "", "  ")
	if err != nil {
		return err
	}
	return writeAtomic(c.lastFile(), append(out, '\n'))
}

func writeAtomic(path string, data []byte) error {
	dir := filepath.Dir(path)
	tmp, err := os.CreateTemp(dir, ".tmp-*")
	if err != nil {
		return err
	}
	name := tmp.Name()
	defer os.Remove(name)
	if _, err := tmp.Write(data); err != nil {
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
	if err := os.Rename(name, path); err != nil {
		return err
	}
	if d, err := os.Open(dir); err == nil {
		_ = d.Sync()
		_ = d.Close()
	}
	return nil
}

func now() string { return time.Now().UTC().Format(time.RFC3339Nano) }

// readImage always reloads the JSON file. There is no shadow all-ones image.
func (c *Controller) readImage() (model.Image, error) {
	return model.Load(c.imagePath)
}

// ImagePath exposes the file the UI should call out as ground truth.
func (c *Controller) ImagePath() string { return c.imagePath }

// State is the full read model sent to the browser.
type State struct {
	Image        model.Image      `json:"image"`
	Digest       string           `json:"digest"`
	ActiveBank   int              `json:"activeBank"`
	Banks        []BankView       `json:"banks"`
	Session      *SessionView     `json:"session"`
	LastSession  *SessionView     `json:"lastSession"`
	WriteActions int              `json:"writeActions"`
	ImagePath    string           `json:"imagePath"`
	ParityTables []ParityTableRow `json:"parityTables"`
}

// BankView augments a bank with derived, human-readable facts.
type BankView struct {
	Index          int    `json:"index"`
	Data           uint16 `json:"data"`
	DataHex        string `json:"dataHex"`
	Mode           uint8  `json:"mode"`
	Calibration    uint8  `json:"calibration"`
	Parity         uint8  `json:"parity"`
	ParityHex      string `json:"parityHex"`
	ExpectedParity uint8  `json:"expectedParity"`
	ExpectedHex    string `json:"expectedHex"`
	ParityOK       bool   `json:"parityOk"`
	Commit         uint8  `json:"commit"`
	Committed      bool   `json:"committed"`
	Active         bool   `json:"active"`
}

// ParityTableRow shows one XOR group for a data word.
type ParityTableRow struct {
	Group     int    `json:"group"`
	Nibble    uint16 `json:"nibble"`
	NibbleHex string `json:"nibbleHex"`
	Xor       int    `json:"xor"`
}

// SessionView is a session plus a few computed fields for the UI.
type SessionView struct {
	Session
	NextStepIndex int    `json:"nextStepIndex"`
	NextKind      string `json:"nextKind"`
	CanStep       bool   `json:"canStep"`
	CanRecover    bool   `json:"canRecover"`
	Phase         string `json:"phase"`
}

func parityTable(data uint16) []ParityTableRow {
	rows := make([]ParityTableRow, 0, 4)
	for j := 0; j < 4; j++ {
		nibble := (data >> (4 * j)) & 0xF
		x := (nibble & 1) ^ ((nibble >> 1) & 1) ^ ((nibble >> 2) & 1) ^ ((nibble >> 3) & 1)
		rows = append(rows, ParityTableRow{Group: j, Nibble: nibble, NibbleHex: fmt.Sprintf("%X", nibble), Xor: int(x)})
	}
	return rows
}

func viewSession(s *Session) *SessionView {
	if s == nil {
		return nil
	}
	v := &SessionView{Session: *s}
	v.NextStepIndex = s.NextStep
	if s.NextStep < len(s.Steps) {
		v.NextKind = s.Steps[s.NextStep].Kind
	}
	v.CanStep = s.Status == SessionReady || s.Status == SessionRunning
	v.CanRecover = s.Status == SessionFaulted || s.Status == SessionStale
	v.Phase = s.Status
	return v
}

// State returns a consistent snapshot. It re-reads the image from disk every
// time, so a fault or an external edit is never hidden by cached state.
func (c *Controller) State() (State, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	img, err := c.readImage()
	if err != nil {
		return State{}, err
	}
	state := State{
		Image:      img,
		Digest:     img.Digest(),
		ActiveBank: img.ActiveBank(),
		ImagePath:  c.imagePath,
	}
	for i, b := range img.Banks {
		expected := model.ComputeParity(b.Data)
		state.Banks = append(state.Banks, BankView{
			Index:          i,
			Data:           b.Data,
			DataHex:        model.DataHex(b.Data),
			Mode:           uint8(b.Data & model.ModeMask),
			Calibration:    uint8(b.Data >> 8),
			Parity:         b.Parity,
			ParityHex:      model.ParityHex(b.Parity),
			ExpectedParity: expected,
			ExpectedHex:    model.ParityHex(expected),
			ParityOK:       model.ParityOK(b),
			Commit:         b.Commit,
			Committed:      b.Commit == 0,
			Active:         i == state.ActiveBank,
		})
	}
	idx := state.ActiveBank
	if idx < 0 {
		idx = 0
	}
	state.ParityTables = parityTable(img.Banks[idx].Data)
	state.Session = viewSession(c.session)
	state.LastSession = viewSession(c.last)
	if c.session != nil {
		state.WriteActions = c.session.WriteActions
	}
	return state, nil
}

// BuildPlan is a pure preview. It reads the image before and after planning
// and proves in the audit that the bytes did not change and no write was
// issued. Invalid plans are returned with the same zero-write audit.
func (c *Controller) BuildPlan(req plan.Request) (plan.Result, error) {
	return c.buildPlanAndRemember(req, false)
}

// BuildPlanAndRemember previews a plan and remembers its request so a later
// Confirm can rebuild it from disk.
func (c *Controller) BuildPlanAndRemember(req plan.Request) (plan.Result, error) {
	return c.buildPlanAndRemember(req, true)
}

func (c *Controller) buildPlanAndRemember(req plan.Request, remember bool) (plan.Result, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	buf, err := os.ReadFile(c.imagePath)
	if err != nil {
		return plan.Result{}, fmt.Errorf("read device image: %w", err)
	}
	img, err := model.Parse(buf)
	if err != nil {
		return plan.Result{}, err
	}
	res := plan.Build(img, req)
	after, err := os.ReadFile(c.imagePath)
	if err != nil {
		return plan.Result{}, fmt.Errorf("read device image after planning: %w", err)
	}
	afterImg, err := model.Parse(after)
	if err != nil {
		return plan.Result{}, err
	}
	res.Audit.ImageDigestBefore = img.Digest()
	res.Audit.ImageDigestAfter = afterImg.Digest()
	res.Audit.WritesIssued = 0
	res.Audit.NoWrites = bytes.Equal(buf, after) && res.Audit.ImageDigestBefore == res.Audit.ImageDigestAfter
	if !res.Audit.NoWrites {
		return plan.Result{}, errors.New("内部错误：规划过程改动了设备图像")
	}
	if remember && res.Status == plan.StatusReady {
		c.rememberPreview(res.PlanID, req)
	}
	return res, nil
}

// rememberPreview stores a plan ID -> request mapping in this controller. It
// is intentionally per-instance (not a global map) so tests and multiple
// images cannot leak plan IDs between controllers.
func (c *Controller) rememberPreview(id string, req plan.Request) {
	if len(c.previews) > 64 {
		c.previews = map[string]plan.Request{}
	}
	c.previews[id] = req
}

// Confirm binds a previewed plan to a write session. The plan is recomputed
// from the current file; if the image digest changed after preview, the
// confirmation is refused and nothing is written.
func (c *Controller) Confirm(planID, digest string) (*Session, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	img, err := c.readImage()
	if err != nil {
		return nil, err
	}
	if img.Digest() != digest {
		return nil, fmt.Errorf("设备图像摘要已变化（预览 %s，当前 %s）：拒绝确认旧计划，未发出任何写动作", short(digest), short(img.Digest()))
	}
	if c.session != nil {
		switch c.session.Status {
		case SessionReady, SessionRunning, SessionFaulted, SessionStale:
			return nil, fmt.Errorf("同设备已有写入会话 %s（状态 %s）；请先完成、恢复或终止", short(c.session.ID), c.session.Status)
		}
	}
	req, ok := c.previews[planID]
	if !ok {
		return nil, fmt.Errorf("未知计划 %s：请先重新预览", short(planID))
	}
	built := plan.Build(img, req)
	if built.Status != plan.StatusReady {
		return nil, fmt.Errorf("计划已失效：%s（%s）；未发出任何写动作", built.Status, built.Message)
	}
	if built.PlanID != planID {
		return nil, errors.New("计划 ID 不匹配当前图像与目标；拒绝确认")
	}
	s := &Session{
		ID:              newID(),
		PlanID:          built.PlanID,
		ConfirmedDigest: digest,
		Target:          built.Target,
		SelectedBank:    built.SelectedBank,
		Steps:           built.Steps,
		Status:          SessionReady,
		Digest:          digest,
		Epoch:           c.epoch,
		Logs: []LogEntry{{
			At: now(), Kind: "confirmed", Writes: 0,
			Message: fmt.Sprintf("确认计划 %s：选择 bank %d，计划写动作 %d 次", short(built.PlanID), built.SelectedBank, built.PlannedWrites),
		}},
	}
	if err := c.saveSession(s); err != nil {
		return nil, err
	}
	c.session = s
	return s, nil
}

// Step executes exactly the next planned step, then pauses. A write step saves
// the image and reloads it from disk before the session advances, so the next
// step can only run after the previous write is durable.
//
// Simulated faults and safety stops are normal outcomes: they set the session
// status and return nil. Only operational failures return an error.
func (c *Controller) Step() (*Session, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.session == nil {
		return nil, errors.New("没有写入会话")
	}
	s := c.session
	if s.Status != SessionReady && s.Status != SessionRunning {
		return nil, fmt.Errorf("会话状态 %s 不能继续执行", s.Status)
	}
	if s.Epoch != c.epoch {
		s.Status = SessionStale
		s.NeedsRePlan = true
		_ = c.saveSession(s)
		return nil, errors.New("进程已重启：必须基于当前图像重新规划")
	}
	if s.NextStep >= len(s.Steps) {
		s.Status = SessionCompleted
		_ = c.saveSession(s)
		return nil, errors.New("没有剩余步骤")
	}
	img, err := c.readImage()
	if err != nil {
		return nil, err
	}
	// The active committed bank must still be valid. A broken parity is
	// reported as corruption before any other comparison: it is never silently
	// bypassed by falling back to an older committed bank.
	active := img.ActiveBank()
	if active < 0 {
		c.stop(s, "fault", "执行前设备没有已提交的 bank；拒绝继续")
		return s, nil
	}
	if !model.ParityOK(img.Banks[active]) {
		c.stop(s, "corruption", fmt.Sprintf("执行前当前配置 bank %d 奇偶损坏；拒绝继续，不回退旧版", active))
		return s, nil
	}
	if img.Digest() != s.Digest {
		c.stop(s, "fault", fmt.Sprintf("执行前图像摘要变化：预期 %s，实际 %s；拒绝继续，未发出写动作", short(s.Digest), short(img.Digest())))
		return s, nil
	}
	step := s.Steps[s.NextStep]
	if s.Fault != nil && s.Fault.StepIndex == s.NextStep {
		return c.applyFault(s, img, step)
	}
	if err := c.runStep(s, img, step); err != nil {
		return nil, err
	}
	// A readback-verify failure stops the session inside runStep. Never advance
	// past a failed verification and never let a later step burn the commit bit.
	if s.Status == SessionFaulted {
		return s, nil
	}
	s.NextStep++
	s.Status = SessionRunning
	if s.NextStep >= len(s.Steps) {
		s.Status = SessionCompleted
	}
	s.Logs = append(s.Logs, LogEntry{
		At: now(), Kind: "step", Writes: s.WriteActions,
		Message: fmt.Sprintf("步骤 %d/%d：%s", step.Index+1, len(s.Steps), step.Label),
	})
	if err := c.saveSession(s); err != nil {
		return nil, err
	}
	return s, nil
}

func (c *Controller) runStep(s *Session, img model.Image, step plan.Step) error {
	switch step.Kind {
	case plan.KindWriteData, plan.KindWriteParity:
		var field string
		var old, desired uint16
		if step.Kind == plan.KindWriteData {
			field, old, desired = "data", img.Banks[step.Bank].Data, uint16(step.New)
			if !model.Burnable(old, desired) {
				return fmt.Errorf("拒绝烧写：%s 旧值 %04X 无法烧成 %04X（存在 0->1 冲突）", field, old, desired)
			}
			img.Banks[step.Bank].Data = desired
		} else {
			field, old, desired = "parity", uint16(img.Banks[step.Bank].Parity), uint16(step.New)
			if !model.Burnable(old, desired) {
				return fmt.Errorf("拒绝烧写：%s 旧值 %X 无法烧成 %X（存在 0->1 冲突）", field, old, desired)
			}
			img.Banks[step.Bank].Parity = uint8(desired)
		}
		if err := model.Save(c.imagePath, img); err != nil {
			return fmt.Errorf("持久化 %s 失败：%w", field, err)
		}
		// Re-read the file: from here on only bytes on disk count.
		persisted, err := c.readImage()
		if err != nil {
			return err
		}
		if persisted.Banks[step.Bank] != img.Banks[step.Bank] {
			return errors.New("持久化读回不一致：设备图像未被正确写入")
		}
		s.Digest = persisted.Digest()
		s.WriteActions++
		return nil
	case plan.KindVerify:
		bank := img.Banks[step.Bank]
		if bank.Data != s.Target.Data || bank.Parity != s.Target.Parity || !model.ParityOK(bank) {
			c.stop(s, "verify-failed", fmt.Sprintf(
				"读回校验失败：bank %d data=%s parity=%s，目标 data=%s parity=%s；提交位保持 1",
				step.Bank, model.DataHex(bank.Data), model.ParityHex(bank.Parity),
				model.DataHex(s.Target.Data), model.ParityHex(s.Target.Parity)))
			return nil
		}
		s.Verified = true
		return nil
	case plan.KindWriteCommit:
		if !s.Verified {
			return errors.New("拒绝烧写提交位：数据与奇偶尚未通过读回校验")
		}
		if img.Banks[step.Bank].Commit != 1 {
			return errors.New("拒绝烧写提交位：该 bank 已提交")
		}
		img.Banks[step.Bank].Commit = 0
		if err := model.Save(c.imagePath, img); err != nil {
			return fmt.Errorf("持久化提交位失败：%w", err)
		}
		persisted, err := c.readImage()
		if err != nil {
			return err
		}
		if persisted.Banks[step.Bank].Commit != 0 {
			return errors.New("提交位写入后读回仍为 1")
		}
		s.Digest = persisted.Digest()
		s.WriteActions++
		return nil
	default:
		return fmt.Errorf("未知步骤类型 %q", step.Kind)
	}
}

func (c *Controller) applyFault(s *Session, img model.Image, step plan.Step) (*Session, error) {
	mode := s.Fault.Mode
	switch mode {
	case FaultAfterStep:
		if err := c.runStep(s, img, step); err != nil {
			return nil, err
		}
		s.Fault = nil
		// A failed readback already set the faulted/corruption status; never
		// advance past it or report success.
		if s.Status == SessionFaulted {
			if err := c.saveSession(s); err != nil {
				return nil, err
			}
			return s, nil
		}
		s.NextStep++
		if s.NextStep >= len(s.Steps) {
			s.Status = SessionCompleted
		} else {
			s.Status = SessionFaulted
			s.FaultAt = fmt.Sprintf("after-step-%d", step.Index)
		}
	case FaultPartialStep:
		if step.Kind == plan.KindWriteData || step.Kind == plan.KindWriteParity {
			if err := c.partialWrite(s, img, step); err != nil {
				c.stop(s, "fault", err.Error())
				return s, nil
			}
			s.Status = SessionFaulted
			s.FaultAt = fmt.Sprintf("partial-step-%d", step.Index)
		} else {
			s.Status = SessionFaulted
			s.FaultAt = fmt.Sprintf("before-step-%d", step.Index)
		}
	default: // FaultBeforeStep
		s.Status = SessionFaulted
		s.FaultAt = fmt.Sprintf("before-step-%d", step.Index)
	}
	s.Fault = nil
	s.Logs = append(s.Logs, LogEntry{At: now(), Kind: "fault", Writes: s.WriteActions,
		Message: fmt.Sprintf("模拟中断于步骤 %d（%s）：零位已保留，旧提交 bank 不变", step.Index, mode)})
	if err := c.saveSession(s); err != nil {
		return nil, err
	}
	return s, nil
}

// partialWrite burns only the first ceil(half) of the step's bits, persists,
// and leaves the rest unburned. This demonstrates that a mid-write interruption
// leaves real, irreversible zeros.
func (c *Controller) partialWrite(s *Session, img model.Image, step plan.Step) error {
	n := len(step.Burns)
	if n == 0 {
		return errors.New("该步骤没有可部分烧写的位")
	}
	k := (n + 1) / 2
	var mask uint16
	for i := 0; i < k; i++ {
		mask |= 1 << step.Burns[i].Bit
	}
	if step.Kind == plan.KindWriteData {
		img.Banks[step.Bank].Data &^= mask
	} else {
		img.Banks[step.Bank].Parity &^= uint8(mask)
	}
	if err := model.Save(c.imagePath, img); err != nil {
		return err
	}
	persisted, err := c.readImage()
	if err != nil {
		return err
	}
	s.Digest = persisted.Digest()
	s.WriteActions++
	s.Logs = append(s.Logs, LogEntry{At: now(), Kind: "partial-write", Writes: s.WriteActions,
		Message: fmt.Sprintf("部分烧写：仅烧掉 %d/%d 位，随后中断；这些零位永久保留", k, n)})
	return nil
}

func (c *Controller) stop(s *Session, kind, message string) {
	s.Status = SessionFaulted
	s.FaultAt = kind
	s.Fault = nil
	s.Logs = append(s.Logs, LogEntry{At: now(), Kind: kind, Writes: s.WriteActions, Message: message})
	_ = c.saveSession(s)
}

// ArmFault sets the interruption point for a live session. It does not write.
func (c *Controller) ArmFault(stepIndex int, mode string) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.session == nil {
		return errors.New("没有写入会话")
	}
	if c.session.Status != SessionReady && c.session.Status != SessionRunning {
		return fmt.Errorf("会话状态 %s 不能设置故障点", c.session.Status)
	}
	if stepIndex < c.session.NextStep || stepIndex >= len(c.session.Steps) {
		return fmt.Errorf("故障点必须在待执行步骤范围内（%d..%d）", c.session.NextStep, len(c.session.Steps)-1)
	}
	switch mode {
	case FaultBeforeStep, FaultAfterStep, FaultPartialStep:
	default:
		return fmt.Errorf("未知故障模式 %q", mode)
	}
	c.session.Fault = &Fault{StepIndex: stepIndex, Mode: mode}
	return c.saveSession(c.session)
}

// Recover archives the faulted/stale session and rebuilds a plan from the
// current image. It is deliberately a fresh plan: no previous compatibility
// result or capacity assumption is reused.
func (c *Controller) Recover(req plan.Request) (plan.Result, *Session, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.session == nil {
		return plan.Result{}, nil, errors.New("没有可恢复的会话")
	}
	old := c.session
	img, err := c.readImage()
	if err != nil {
		return plan.Result{}, nil, err
	}
	built := plan.Build(img, req)
	built.Audit.WritesIssued = 0
	built.Audit.ImageDigestBefore = img.Digest()
	// Delete the live session file but remember the old session for auditing.
	old.Status = SessionAborted
	old.NeedsRePlan = false
	old.Fault = nil
	old.Logs = append(old.Logs, LogEntry{At: now(), Kind: "replan", Writes: old.WriteActions,
		Message: "基于当前设备图像重新规划；不沿用旧容量判断，不撤销任何已烧零位"})
	if err := c.saveLast(old); err != nil {
		return plan.Result{}, nil, err
	}
	c.last = old
	c.session = nil
	_ = os.Remove(c.sessionFile())
	if built.Status == plan.StatusReady {
		c.rememberPreview(built.PlanID, req)
	}
	return built, old, nil
}

// Abort marks a session aborted without touching the image.
func (c *Controller) Abort() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.session == nil {
		return errors.New("没有写入会话")
	}
	c.session.Status = SessionAborted
	c.session.NeedsRePlan = false
	c.session.Fault = nil
	c.session.Logs = append(c.session.Logs, LogEntry{At: now(), Kind: "abort", Writes: c.session.WriteActions,
		Message: "操作员终止会话；已烧写的零位不会撤销"})
	return c.saveSession(c.session)
}

// RequestFromTarget is the JSON contract for plan/recover.
type RequestFromTarget struct {
	Mode        *uint8 `json:"mode"`
	Calibration *uint8 `json:"calibration"`
}

// ToPlanRequest converts the wire request.
func (r RequestFromTarget) ToPlanRequest() plan.Request {
	return plan.Request{Mode: r.Mode, Calibration: r.Calibration}
}

func short(s string) string {
	if len(s) > 12 {
		return s[:12]
	}
	return s
}

func newID() string {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		return fmt.Sprintf("s%d", time.Now().UnixNano())
	}
	return hex.EncodeToString(b[:])
}
