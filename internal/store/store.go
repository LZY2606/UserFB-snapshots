// Package store is the JSON-file backed persistence for flows, sessions and
// collector requests. It is intentionally dependency-free and adequate for
// the offline prototype; every mutation is persisted atomically.
package store

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"

	"flowprototype/internal/engine"
	"flowprototype/internal/model"
	"flowprototype/internal/validate"
)

const (
	flowsFile    = "flows.json"
	sessionsFile = "sessions.json"
	requestsFile = "requests.json"
	demoFlowID   = "flow_demo_device_setup"
)

// PlayRequest is the API-level activation request.
type PlayRequest struct {
	ButtonID   string `json:"buttonId"`
	FromStepID string `json:"fromStepId"`
	Nonce      string `json:"nonce"`
}

// Store holds all persisted state in memory with a single mutex.
type Store struct {
	dir string
	mu  sync.RWMutex

	flows    []*model.Flow
	sessions []*model.Session
	requests []*model.DeviceRequest
}

// Open loads (or initializes) the store in dir.
func Open(dir string) (*Store, error) {
	if dir == "" {
		dir = "data"
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return nil, fmt.Errorf("创建数据目录 %s 失败：%w", dir, err)
	}
	s := &Store{dir: dir}
	if err := s.load(); err != nil {
		return nil, err
	}
	return s, nil
}

func (s *Store) load() error {
	if err := loadJSON(filepath.Join(s.dir, flowsFile), &s.flows); err != nil {
		return err
	}
	if err := loadJSON(filepath.Join(s.dir, sessionsFile), &s.sessions); err != nil {
		return err
	}
	if err := loadJSON(filepath.Join(s.dir, requestsFile), &s.requests); err != nil {
		return err
	}
	return nil
}

func loadJSON(path string, dst any) error {
	b, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return fmt.Errorf("读取 %s 失败：%w", path, err)
	}
	if len(bytesTrimSpace(b)) == 0 {
		return nil
	}
	if err := json.Unmarshal(b, dst); err != nil {
		return fmt.Errorf("解析 %s 失败：%w", path, err)
	}
	return nil
}

func bytesTrimSpace(b []byte) []byte {
	for len(b) > 0 && (b[0] == ' ' || b[0] == '\n' || b[0] == '\t' || b[0] == '\r') {
		b = b[1:]
	}
	return b
}

func (s *Store) persistLocked() error {
	if err := writeAtomic(filepath.Join(s.dir, flowsFile), s.flows); err != nil {
		return err
	}
	if err := writeAtomic(filepath.Join(s.dir, sessionsFile), s.sessions); err != nil {
		return err
	}
	if err := writeAtomic(filepath.Join(s.dir, requestsFile), s.requests); err != nil {
		return err
	}
	return nil
}

func writeAtomic(path string, v any) error {
	b, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		return err
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// ---------- flows ----------

// ListFlows returns all flows ordered by creation.
func (s *Store) ListFlows() []*model.Flow {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]*model.Flow, len(s.flows))
	copy(out, s.flows)
	return out
}

// GetFlow returns a flow by id.
func (s *Store) GetFlow(id string) (*model.Flow, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	for _, f := range s.flows {
		if f.ID == id {
			return f, true
		}
	}
	return nil, false
}

// UpsertFlow validates and stores a flow. If f.ID is empty one is assigned.
func (s *Store) UpsertFlow(f *model.Flow) (*model.Flow, error) {
	if err := validate.NormalizeFlow(f); err != nil {
		return nil, err
	}
	now := time.Now().UTC().Format(model.TimestampLayout)
	s.mu.Lock()
	defer s.mu.Unlock()
	for i, existing := range s.flows {
		if existing.ID == f.ID {
			f.CreatedAt = existing.CreatedAt
			f.UpdatedAt = now
			f.Version = existing.Version + 1
			s.flows[i] = f
			if err := s.persistLocked(); err != nil {
				return nil, err
			}
			return f, nil
		}
	}
	if f.ID == "" {
		f.ID = engine.NewID("flow", time.Now())
	}
	f.CreatedAt = now
	f.UpdatedAt = now
	if f.Version == 0 {
		f.Version = 1
	}
	s.flows = append(s.flows, f)
	if err := s.persistLocked(); err != nil {
		return nil, err
	}
	return f, nil
}

// DeleteFlow removes a flow definition. Existing sessions keep their own
// snapshot and remain playable.
func (s *Store) DeleteFlow(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	for i, f := range s.flows {
		if f.ID == id {
			s.flows = append(s.flows[:i], s.flows[i+1:]...)
			return s.persistLocked()
		}
	}
	return &engine.NotFoundError{Msg: "流程不存在：" + id}
}

// ---------- sessions ----------

// SessionSummary is the list-row projection.
type SessionSummary struct {
	ID             string `json:"id"`
	FlowID         string `json:"flowId"`
	FlowName       string `json:"flowName"`
	Name           string `json:"name"`
	ActiveBranchID string `json:"activeBranchId"`
	StepCount      int    `json:"stepCount"`
	PendingCount   int    `json:"pendingCount"`
	CreatedAt      string `json:"createdAt"`
	UpdatedAt      string `json:"updatedAt"`
}

// ListSessions returns summaries newest-first.
func (s *Store) ListSessions() []SessionSummary {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]SessionSummary, 0, len(s.sessions))
	for _, sess := range s.sessions {
		pending := 0
		for _, r := range s.requests {
			if r.SessionID == sess.ID && r.Status == model.ReqPending {
				pending++
			}
		}
		out = append(out, SessionSummary{
			ID: sess.ID, FlowID: sess.FlowID, FlowName: sess.FlowName,
			Name: sess.Name, ActiveBranchID: sess.ActiveBranchID,
			StepCount: len(sess.Steps), PendingCount: pending,
			CreatedAt: sess.CreatedAt, UpdatedAt: sess.UpdatedAt,
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt > out[j].CreatedAt })
	return out
}

// GetSession returns a session by id.
func (s *Store) GetSession(id string) (*model.Session, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	for _, sess := range s.sessions {
		if sess.ID == id {
			return sess, true
		}
	}
	return nil, false
}

// CreateSession snapshots the current flow and creates the root step.
func (s *Store) CreateSession(flowID, name string) (*model.Session, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var flow *model.Flow
	for _, f := range s.flows {
		if f.ID == flowID {
			flow = f
			break
		}
	}
	if flow == nil {
		return nil, &engine.NotFoundError{Msg: "流程不存在：" + flowID}
	}
	snap, err := cloneFlow(flow)
	if err != nil {
		return nil, err
	}
	now := time.Now().UTC().Format(model.TimestampLayout)
	rootVars := engine.InitialVars(snap)
	sess := &model.Session{
		ID:             engine.NewID("sess", time.Now()),
		FlowID:         snap.ID,
		FlowName:       snap.Name,
		Name:           name,
		Flow:           *snap,
		ActiveBranchID: "main",
		Steps:          []*model.Step{},
		CreatedAt:      now,
		UpdatedAt:      now,
	}
	if sess.Name == "" {
		sess.Name = fmt.Sprintf("播放 · %s", snap.Name)
	}
	root := &model.Step{
		ID:           engine.NewID("st", time.Now()),
		Seq:          1,
		Kind:         "root",
		ParentID:     "",
		BranchID:     "main",
		PageBeforeID: snap.StartPageID,
		PageAfterID:  snap.StartPageID,
		VarsBefore:   cloneAnyMap(rootVars),
		VarsAfter:    cloneAnyMap(rootVars),
		CreatedAt:    now,
	}
	sess.Steps = append(sess.Steps, root)
	s.sessions = append(s.sessions, sess)
	if err := s.persistLocked(); err != nil {
		return nil, err
	}
	return sess, nil
}

// Play activates a button and appends the resulting step and requests.
func (s *Store) Play(sessionID string, req PlayRequest) (*model.Step, []*model.DeviceRequest, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var sess *model.Session
	for _, x := range s.sessions {
		if x.ID == sessionID {
			sess = x
			break
		}
	}
	if sess == nil {
		return nil, nil, false, &engine.NotFoundError{Msg: "播放会话不存在：" + sessionID}
	}
	out, err := engine.BuildPlay(engine.PlayInput{
		Session:    sess,
		ButtonID:   req.ButtonID,
		FromStepID: req.FromStepID,
		Nonce:      req.Nonce,
		Now:        time.Now,
		NewID:      func(prefix string) string { return engine.NewID(prefix, time.Now()) },
	})
	if err != nil {
		return nil, nil, false, err
	}
	if out.Duplicate {
		reqs := s.requestsByStepLocked(sess.ID, out.Step.ID)
		return out.Step, reqs, true, nil
	}
	sess.Steps = append(sess.Steps, out.Step)
	s.requests = append(s.requests, out.CreatedRequests...)
	sess.ActiveBranchID = out.BranchID
	sess.UpdatedAt = out.Step.CreatedAt
	if err := s.persistLocked(); err != nil {
		return nil, nil, false, err
	}
	return out.Step, out.CreatedRequests, false, nil
}

// SetActiveBranch switches the session's current branch pointer.
func (s *Store) SetActiveBranch(sessionID, branchID string) (*model.Session, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var sess *model.Session
	for _, x := range s.sessions {
		if x.ID == sessionID {
			sess = x
			break
		}
	}
	if sess == nil {
		return nil, &engine.NotFoundError{Msg: "播放会话不存在：" + sessionID}
	}
	branches := engine.BuildBranches(sess)
	ok := false
	for _, b := range branches {
		if b.ID == branchID {
			ok = true
		}
	}
	if !ok {
		return nil, &engine.ValidationError{Msg: "分支不存在：" + branchID}
	}
	sess.ActiveBranchID = branchID
	sess.UpdatedAt = time.Now().UTC().Format(model.TimestampLayout)
	if err := s.persistLocked(); err != nil {
		return nil, err
	}
	return sess, nil
}

// GetStep returns one step of a session.
func (s *Store) GetStep(sessionID, stepID string) (*model.Step, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	sess, ok := s.getSessionLocked(sessionID)
	if !ok {
		return nil, false
	}
	return engine.FindStep(sess, stepID)
}

func (s *Store) getSessionLocked(id string) (*model.Session, bool) {
	for _, sess := range s.sessions {
		if sess.ID == id {
			return sess, true
		}
	}
	return nil, false
}

// ---------- collector ----------

// ListRequests returns collector records, optionally filtered by session.
func (s *Store) ListRequests(sessionID string) []*model.DeviceRequest {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make([]*model.DeviceRequest, 0, len(s.requests))
	for _, r := range s.requests {
		if sessionID == "" || r.SessionID == sessionID {
			out = append(out, r)
		}
	}
	return out
}

func (s *Store) requestsByStepLocked(sessionID, stepID string) []*model.DeviceRequest {
	out := []*model.DeviceRequest{}
	for _, r := range s.requests {
		if r.SessionID == sessionID && r.StepID == stepID {
			out = append(out, r)
		}
	}
	return out
}

// SetRequestStatus simulates a device response (confirm/reject). Terminal
// transitions are idempotent: repeating them returns Changed=false.
func (s *Store) SetRequestStatus(id string, status model.RequestStatus, note string) (*model.DeviceRequest, bool, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var req *model.DeviceRequest
	for _, r := range s.requests {
		if r.ID == id {
			req = r
			break
		}
	}
	if req == nil {
		return nil, false, &engine.NotFoundError{Msg: "收集器中没有请求 " + id}
	}
	if req.Status == status {
		return req, false, nil
	}
	if req.Status != model.ReqPending {
		// A confirmed/rejected request cannot silently change outcome.
		return req, false, &engine.ValidationError{Msg: fmt.Sprintf("请求 %s 已是 %s 状态，不能重复变更", id, req.Status)}
	}
	now := time.Now().UTC().Format(model.TimestampLayout)
	req.Status = status
	req.UpdatedAt = now
	if status == model.ReqConfirmed {
		req.ConfirmedAt = now
	}
	req.ConfirmNote = note
	if err := s.persistLocked(); err != nil {
		return nil, false, err
	}
	return req, true, nil
}

// ---------- helpers ----------

func cloneFlow(f *model.Flow) (*model.Flow, error) {
	b, err := json.Marshal(f)
	if err != nil {
		return nil, err
	}
	var out model.Flow
	if err := json.Unmarshal(b, &out); err != nil {
		return nil, err
	}
	return &out, nil
}

func cloneAnyMap(in map[string]any) map[string]any {
	b, _ := json.Marshal(in)
	var out map[string]any
	_ = json.Unmarshal(b, &out)
	return out
}

// DemoFlowID exposes the stable seed flow id.
func DemoFlowID() string { return demoFlowID }
