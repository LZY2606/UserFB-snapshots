package web

import (
	"encoding/json"
	"net/http"
	"sync"

	"hotswap-debugger/internal/interp"
)

// Session 持有一个调试会话。所有请求串行化处理，保证暂停/替换/单步
// 的顺序与动作记录一致。
type Session struct {
	mu sync.Mutex
	vm *interp.VM
}

func NewSession(source string) (*Session, error) {
	vm, err := interp.NewVM(source)
	if err != nil {
		return nil, err
	}
	return &Session{vm: vm}, nil
}

type apiResponse struct {
	OK       bool            `json:"ok"`
	Error    string          `json:"error,omitempty"`
	Snapshot interp.Snapshot `json:"snapshot"`
	Extra    any             `json:"extra,omitempty"`
}

func (s *Session) writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func (s *Session) ok(w http.ResponseWriter, extra any) {
	s.writeJSON(w, http.StatusOK, apiResponse{OK: true, Snapshot: s.vm.Snapshot(), Extra: extra})
}

func (s *Session) fail(w http.ResponseWriter, status int, err error) {
	s.writeJSON(w, status, apiResponse{OK: false, Error: err.Error(), Snapshot: s.vm.Snapshot()})
}

func decode(r *http.Request, v any) error {
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	return dec.Decode(v)
}

// Handle 挂载全部 JSON API 路由，返回可被 httptest 或真实服务器使用的 handler。
func (s *Session) Handle() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/api/state", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		defer s.mu.Unlock()
		s.ok(w, nil)
	})
	mux.HandleFunc("/api/reset", s.handleReset)
	mux.HandleFunc("/api/step", s.handleStep)
	mux.HandleFunc("/api/check-source", s.handleCheckSource)
	mux.HandleFunc("/api/replace", s.handleReplace)
	mux.HandleFunc("/api/breakpoints", s.handleBreakpoint)
	mux.HandleFunc("/api/breakpoints/confirm", s.handleConfirm)
	mux.HandleFunc("/api/breakpoints/remove", s.handleRemove)
	mux.HandleFunc("/api/actions", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		defer s.mu.Unlock()
		s.writeJSON(w, http.StatusOK, map[string]any{
			"ok": true, "actions": s.vm.Actions(), "script": s.vm.Script(),
		})
	})
	mux.HandleFunc("/api/replay", s.handleReplay)
	return mux
}

type resetReq struct {
	Source string `json:"source"`
}

func (s *Session) handleReset(w http.ResponseWriter, r *http.Request) {
	var req resetReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	vm, err := interp.NewVM(req.Source)
	if err != nil {
		// 源码有语法错误：保留旧会话，只返回错误，符合“错误新版本不影响当前程序”。
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.vm = vm
	s.ok(w, nil)
}

type stepReq struct {
	Mode string `json:"mode"`
}

func (s *Session) handleStep(w http.ResponseWriter, r *http.Request) {
	var req stepReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	mode := interp.StepMode(req.Mode)
	switch mode {
	case interp.StepInto, interp.StepOver, interp.StepOut, interp.StepRun:
	default:
		s.fail(w, http.StatusBadRequest, errInvalidStep(req.Mode))
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.vm.Step(mode); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.ok(w, map[string]any{"pauseWhy": s.vm.Snapshot().PauseWhy})
}

type sourceReq struct {
	Name   string `json:"name"`
	Source string `json:"source"`
}

// handleCheckSource 只编译不发布，供编辑器实时反馈语法错误。
func (s *Session) handleCheckSource(w http.ResponseWriter, r *http.Request) {
	var req sourceReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	comp, err := s.vm.CheckReplacement(req.Name, req.Source)
	if err != nil {
		s.writeJSON(w, http.StatusOK, map[string]any{"ok": false, "error": err.Error()})
		return
	}
	s.writeJSON(w, http.StatusOK, map[string]any{
		"ok": true, "label": comp.Label, "arity": comp.Arity,
		"statements": len(comp.Stmts),
	})
}

func (s *Session) handleReplace(w http.ResponseWriter, r *http.Request) {
	var req sourceReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	report, err := s.vm.ApplyReplacement(req.Name, req.Source)
	if err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.ok(w, map[string]any{"report": report})
}

type bpReq struct {
	CompID int           `json:"compId"`
	Stmt   interp.StmtID `json:"stmt"`
}

func (s *Session) handleBreakpoint(w http.ResponseWriter, r *http.Request) {
	var req bpReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	bp, err := s.vm.SetBreakpoint(req.CompID, req.Stmt)
	if err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.ok(w, map[string]any{"breakpoint": bp})
}

type confirmReq struct {
	BpID int           `json:"bpId"`
	Stmt interp.StmtID `json:"stmt"`
}

func (s *Session) handleConfirm(w http.ResponseWriter, r *http.Request) {
	var req confirmReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.vm.ConfirmBreakpoint(req.BpID, req.Stmt); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.ok(w, nil)
}

type removeReq struct {
	BpID int `json:"bpId"`
}

func (s *Session) handleRemove(w http.ResponseWriter, r *http.Request) {
	var req removeReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := s.vm.RemoveBreakpoint(req.BpID); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.ok(w, nil)
}

type replayReq struct {
	Script interp.ReplayScript `json:"script"`
}

func (s *Session) handleReplay(w http.ResponseWriter, r *http.Request) {
	var req replayReq
	if err := decode(r, &req); err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	vm, err := interp.Replay(req.Script)
	if err != nil {
		s.fail(w, http.StatusBadRequest, err)
		return
	}
	s.vm = vm
	s.ok(w, map[string]any{"actions": vm.Actions()})
}
