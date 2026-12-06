// Package server wires the store and engine to the HTTP API and the embedded
// browser application.
package server

import (
	"encoding/json"
	"errors"
	"io/fs"
	"log"
	"net/http"
	"strings"
	"time"

	"flowprototype/internal/engine"
	"flowprototype/internal/model"
	"flowprototype/internal/seed"
	"flowprototype/internal/store"
)

// Server holds application dependencies.
type Server struct {
	Store *store.Store
	webFS fs.FS // optional embedded web root
}

// New creates a Server. webFS may be nil for API-only/in-process test use.
func New(st *store.Store, webFS fs.FS) *Server {
	return &Server{Store: st, webFS: webFS}
}

// SessionView is the full playback state delivered to the UI and checks.
type SessionView struct {
	Session  *model.Session         `json:"session"`
	Branches []model.BranchInfo     `json:"branches"`
	Requests []*model.DeviceRequest `json:"requests"`
}

// PlayResponse is returned by the activate endpoint.
type PlayResponse struct {
	View            SessionView            `json:"view"`
	Step            *model.Step            `json:"step"`
	CreatedRequests []*model.DeviceRequest `json:"createdRequests"`
	Duplicate       bool                   `json:"duplicate"`
}

// BuildView assembles a SessionView.
func BuildView(st *store.Store, sess *model.Session) SessionView {
	return SessionView{
		Session:  sess,
		Branches: engine.BuildBranches(sess),
		Requests: st.ListRequests(sess.ID),
	}
}

// Handler builds the routed http.Handler.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/health", s.handleHealth)

	mux.HandleFunc("GET /api/flows", s.handleListFlows)
	mux.HandleFunc("POST /api/flows", s.handleCreateFlow)
	mux.HandleFunc("POST /api/flows/demo", s.handleDemoFlow)
	mux.HandleFunc("GET /api/flows/{id}", s.handleGetFlow)
	mux.HandleFunc("PUT /api/flows/{id}", s.handleUpdateFlow)
	mux.HandleFunc("DELETE /api/flows/{id}", s.handleDeleteFlow)

	mux.HandleFunc("GET /api/sessions", s.handleListSessions)
	mux.HandleFunc("POST /api/sessions", s.handleCreateSession)
	mux.HandleFunc("GET /api/sessions/{id}", s.handleGetSession)
	mux.HandleFunc("POST /api/sessions/{id}/play", s.handlePlay)
	mux.HandleFunc("POST /api/sessions/{id}/branch", s.handleSetBranch)
	mux.HandleFunc("GET /api/sessions/{id}/steps/{stepId}", s.handleGetStep)

	mux.HandleFunc("GET /api/collector/requests", s.handleListRequests)
	mux.HandleFunc("POST /api/collector/requests/{id}/confirm", s.handleConfirmRequest)
	mux.HandleFunc("POST /api/collector/requests/{id}/reject", s.handleRejectRequest)

	if s.webFS != nil {
		fileServer := http.FileServer(http.FS(s.webFS))
		mux.Handle("GET /", http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			// The prototype is iterated locally; never cache assets so a
			// refreshed browser always runs the latest build. FileServer
			// serves index.html for the "/" directory automatically.
			w.Header().Set("Cache-Control", "no-cache, no-store, must-revalidate")
			fileServer.ServeHTTP(w, r)
		}))
	}

	return logging(recoverer(mux))
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"service": "flow-prototype",
		"time":    time.Now().UTC().Format(model.TimestampLayout),
	})
}

// ---------- flows ----------

func (s *Server) handleListFlows(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"flows": s.Store.ListFlows()})
}

func (s *Server) handleCreateFlow(w http.ResponseWriter, r *http.Request) {
	var f model.Flow
	if err := decodeJSON(r, &f); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	f.ID = "" // server assigns on create
	saved, err := s.Store.UpsertFlow(&f)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusCreated, saved)
}

func (s *Server) handleGetFlow(w http.ResponseWriter, r *http.Request) {
	f, ok := s.Store.GetFlow(r.PathValue("id"))
	if !ok {
		writeError(w, http.StatusNotFound, errors.New("流程不存在"))
		return
	}
	writeJSON(w, http.StatusOK, f)
}

func (s *Server) handleUpdateFlow(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	var f model.Flow
	if err := decodeJSON(r, &f); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	f.ID = id // path wins
	saved, err := s.Store.UpsertFlow(&f)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, saved)
}

func (s *Server) handleDeleteFlow(w http.ResponseWriter, r *http.Request) {
	if err := s.Store.DeleteFlow(r.PathValue("id")); err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"ok": true})
}

func (s *Server) handleDemoFlow(w http.ResponseWriter, r *http.Request) {
	id := store.DemoFlowID()
	if f, ok := s.Store.GetFlow(id); ok {
		writeJSON(w, http.StatusOK, f)
		return
	}
	f := seed.DemoFlow()
	saved, err := s.Store.UpsertFlow(f)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, saved)
}

// ---------- sessions ----------

func (s *Server) handleListSessions(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{"sessions": s.Store.ListSessions()})
}

func (s *Server) handleCreateSession(w http.ResponseWriter, r *http.Request) {
	var req struct {
		FlowID string `json:"flowId"`
		Name   string `json:"name"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	if strings.TrimSpace(req.FlowID) == "" {
		writeError(w, http.StatusBadRequest, errors.New("flowId 不能为空"))
		return
	}
	sess, err := s.Store.CreateSession(req.FlowID, req.Name)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusCreated, BuildView(s.Store, sess))
}

func (s *Server) handleGetSession(w http.ResponseWriter, r *http.Request) {
	sess, ok := s.Store.GetSession(r.PathValue("id"))
	if !ok {
		writeError(w, http.StatusNotFound, errors.New("播放会话不存在"))
		return
	}
	writeJSON(w, http.StatusOK, BuildView(s.Store, sess))
}

func (s *Server) handlePlay(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	var req store.PlayRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	if strings.TrimSpace(req.ButtonID) == "" {
		writeError(w, http.StatusBadRequest, errors.New("buttonId 不能为空"))
		return
	}
	step, created, duplicate, err := s.Store.Play(id, req)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	sess, ok := s.Store.GetSession(id)
	if !ok {
		writeError(w, http.StatusNotFound, errors.New("播放会话不存在"))
		return
	}
	writeJSON(w, http.StatusOK, PlayResponse{
		View:            BuildView(s.Store, sess),
		Step:            step,
		CreatedRequests: created,
		Duplicate:       duplicate,
	})
}

func (s *Server) handleSetBranch(w http.ResponseWriter, r *http.Request) {
	var req struct {
		BranchID string `json:"branchId"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	sess, err := s.Store.SetActiveBranch(r.PathValue("id"), req.BranchID)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, BuildView(s.Store, sess))
}

func (s *Server) handleGetStep(w http.ResponseWriter, r *http.Request) {
	sessionID := r.PathValue("id")
	stepID := r.PathValue("stepId")
	step, ok := s.Store.GetStep(sessionID, stepID)
	if !ok {
		writeError(w, http.StatusNotFound, errors.New("步骤不存在"))
		return
	}
	sess, _ := s.Store.GetSession(sessionID)
	page, found := engine.FindPage(&sess.Flow, step.PageAfterID)
	resp := map[string]any{
		"step":         step,
		"pageId":       step.PageAfterID,
		"pageAfterId":  step.PageAfterID,
		"vars":         step.VarsAfter,
		"renderedBody": "",
		"page":         nil,
	}
	if found {
		resp["page"] = page
		resp["renderedBody"] = engine.RenderBody(page.Body, step.VarsAfter)
	}
	writeJSON(w, http.StatusOK, resp)
}

// ---------- collector ----------

func (s *Server) handleListRequests(w http.ResponseWriter, r *http.Request) {
	sessionID := r.URL.Query().Get("sessionId")
	writeJSON(w, http.StatusOK, map[string]any{"requests": s.Store.ListRequests(sessionID)})
}

func (s *Server) handleConfirmRequest(w http.ResponseWriter, r *http.Request) {
	s.handleStatusRequest(w, r, model.ReqConfirmed)
}

func (s *Server) handleRejectRequest(w http.ResponseWriter, r *http.Request) {
	s.handleStatusRequest(w, r, model.ReqRejected)
}

func (s *Server) handleStatusRequest(w http.ResponseWriter, r *http.Request, status model.RequestStatus) {
	var req struct {
		Note string `json:"note"`
	}
	// Body is optional.
	if r.Body != nil && r.ContentLength != 0 {
		_ = json.NewDecoder(http.MaxBytesReader(w, r.Body, 1<<16)).Decode(&req)
	}
	rec, changed, err := s.Store.SetRequestStatus(r.PathValue("id"), status, req.Note)
	if err != nil {
		writeStoreError(w, err)
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"request": rec, "changed": changed})
}

// ---------- helpers ----------

func decodeJSON(r *http.Request, dst any) error {
	dec := json.NewDecoder(http.MaxBytesReader(nil, r.Body, 1<<20))
	if err := dec.Decode(dst); err != nil {
		return errors.New("请求体不是有效的 JSON：" + err.Error())
	}
	return nil
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeError(w http.ResponseWriter, status int, err error) {
	writeJSON(w, status, map[string]any{"error": map[string]any{"message": err.Error()}})
}

func writeStoreError(w http.ResponseWriter, err error) {
	var nf *engine.NotFoundError
	if errors.As(err, &nf) {
		writeError(w, http.StatusNotFound, err)
		return
	}
	var ve *engine.ValidationError
	if errors.As(err, &ve) {
		writeError(w, http.StatusBadRequest, err)
		return
	}
	// Validation/normalization errors are client input problems.
	writeError(w, http.StatusBadRequest, err)
}

type statusRecorder struct {
	http.ResponseWriter
	status int
}

func (r *statusRecorder) WriteHeader(code int) {
	r.status = code
	r.ResponseWriter.WriteHeader(code)
}

func logging(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		rec := &statusRecorder{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(rec, r)
		if strings.HasPrefix(r.URL.Path, "/api/") {
			log.Printf("%s %s -> %d (%s)", r.Method, r.URL.RequestURI(), rec.status, time.Since(start).Round(time.Millisecond))
		}
	})
}

func recoverer(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		defer func() {
			if rec := recover(); rec != nil {
				log.Printf("panic: %v", rec)
				writeError(w, http.StatusInternalServerError, errors.New("服务器内部错误"))
			}
		}()
		next.ServeHTTP(w, r)
	})
}
