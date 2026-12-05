package main

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"sync"
	"time"
)

// Trace 是一次分发的完整录制（步骤、观察者投影、副作用记录）。
// Payload 原样保存前端提交的 JSON，回放由前端纯读取完成，服务端只做会话存储。
type Trace struct {
	ID        string          `json:"id"`
	Name      string          `json:"name"`
	CreatedAt time.Time       `json:"createdAt"`
	Payload   json.RawMessage `json:"payload"`
}

// Session 是一个本地教学会话：可保存当前节点树工作区与多条录制轨迹。
type Session struct {
	ID        string          `json:"id"`
	Name      string          `json:"name"`
	CreatedAt time.Time       `json:"createdAt"`
	UpdatedAt time.Time       `json:"updatedAt"`
	Workspace json.RawMessage `json:"workspace,omitempty"`
	Traces    []Trace         `json:"traces"`
}

type SessionSummary struct {
	ID         string    `json:"id"`
	Name       string    `json:"name"`
	CreatedAt  time.Time `json:"createdAt"`
	UpdatedAt  time.Time `json:"updatedAt"`
	TraceCount int       `json:"traceCount"`
}

type Store struct {
	mu       sync.Mutex
	dir      string
	memOnly  bool
	sessions map[string]*Session
}

func NewStore(dir string) *Store {
	s := &Store{dir: dir, sessions: make(map[string]*Session)}
	if dir == "" {
		s.memOnly = true
		return s
	}
	if err := os.MkdirAll(dir, 0o755); err != nil {
		fmt.Fprintf(os.Stderr, "警告: 无法创建数据目录 %s: %v；会话仅保留在内存中\n", dir, err)
		s.memOnly = true
		return s
	}
	raw, err := os.ReadFile(filepath.Join(dir, "store.json"))
	if err == nil {
		var snap struct {
			Sessions []*Session `json:"sessions"`
		}
		if json.Unmarshal(raw, &snap) == nil {
			for _, sess := range snap.Sessions {
				if sess == nil || sess.ID == "" {
					continue
				}
				if sess.Traces == nil {
					sess.Traces = []Trace{}
				}
				s.sessions[sess.ID] = sess
			}
		}
	}
	return s
}

func newID(prefix string) string {
	b := make([]byte, 4)
	_, _ = rand.Read(b)
	return fmt.Sprintf("%s_%d_%s", prefix, time.Now().UnixMilli(), hex.EncodeToString(b))
}

// persistLocked 调用方必须持有 s.mu。
func (s *Store) persistLocked() {
	if s.memOnly {
		return
	}
	sessions := make([]*Session, 0, len(s.sessions))
	for _, sess := range s.sessions {
		sessions = append(sessions, sess)
	}
	sort.Slice(sessions, func(i, j int) bool { return sessions[i].CreatedAt.Before(sessions[j].CreatedAt) })
	data, err := json.MarshalIndent(struct {
		Sessions []*Session `json:"sessions"`
	}{Sessions: sessions}, "", "  ")
	if err != nil {
		return
	}
	finalPath := filepath.Join(s.dir, "store.json")
	tmpPath := filepath.Join(s.dir, "store.json.tmp")
	if err := os.WriteFile(tmpPath, data, 0o644); err != nil {
		return
	}
	_ = os.Rename(tmpPath, finalPath)
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func readLimitedJSON(w http.ResponseWriter, r *http.Request, limit int64) ([]byte, error) {
	r.Body = http.MaxBytesReader(w, r.Body, limit)
	raw, err := io.ReadAll(r.Body)
	if err != nil {
		return nil, err
	}
	if len(raw) == 0 {
		return nil, io.EOF
	}
	if !json.Valid(raw) {
		return nil, fmt.Errorf("请求体不是合法 JSON")
	}
	return raw, nil
}

func (s *Store) handleList(w http.ResponseWriter, _ *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]SessionSummary, 0, len(s.sessions))
	for _, sess := range s.sessions {
		out = append(out, SessionSummary{
			ID:         sess.ID,
			Name:       sess.Name,
			CreatedAt:  sess.CreatedAt,
			UpdatedAt:  sess.UpdatedAt,
			TraceCount: len(sess.Traces),
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt.After(out[j].CreatedAt) })
	writeJSON(w, http.StatusOK, out)
}

func (s *Store) handleCreate(w http.ResponseWriter, r *http.Request) {
	name := ""
	if raw, err := readLimitedJSON(w, r, 1<<20); err == nil {
		var meta struct {
			Name string `json:"name"`
		}
		_ = json.Unmarshal(raw, &meta)
		name = meta.Name
	} else if err != io.EOF {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	if name == "" {
		name = "本地会话 " + time.Now().Format("01-02 15:04:05")
	}
	now := time.Now()
	sess := &Session{
		ID:        newID("s"),
		Name:      name,
		CreatedAt: now,
		UpdatedAt: now,
		Traces:    []Trace{},
	}
	s.mu.Lock()
	s.sessions[sess.ID] = sess
	s.persistLocked()
	s.mu.Unlock()
	writeJSON(w, http.StatusCreated, sess)
}

func (s *Store) getLocked(id string) (*Session, bool) {
	sess, ok := s.sessions[id]
	return sess, ok
}

func (s *Store) handleGet(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	s.mu.Lock()
	defer s.mu.Unlock()
	sess, ok := s.getLocked(id)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "会话不存在: " + id})
		return
	}
	writeJSON(w, http.StatusOK, sess)
}

func (s *Store) handleDelete(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	s.mu.Lock()
	_, ok := s.sessions[id]
	if ok {
		delete(s.sessions, id)
		s.persistLocked()
	}
	s.mu.Unlock()
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "会话不存在: " + id})
		return
	}
	writeJSON(w, http.StatusOK, map[string]bool{"ok": true})
}

func (s *Store) handleWorkspace(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	raw, err := readLimitedJSON(w, r, 4<<20)
	if err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	sess, ok := s.getLocked(id)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "会话不存在: " + id})
		return
	}
	sess.Workspace = append(json.RawMessage(nil), raw...)
	sess.UpdatedAt = time.Now()
	s.persistLocked()
	writeJSON(w, http.StatusOK, map[string]any{"ok": true, "updatedAt": sess.UpdatedAt})
}

func (s *Store) handleAddTrace(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	raw, err := readLimitedJSON(w, r, 8<<20)
	if err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": err.Error()})
		return
	}
	var meta struct {
		ID   string `json:"id"`
		Name string `json:"name"`
	}
	_ = json.Unmarshal(raw, &meta)
	traceID := meta.ID
	if traceID == "" {
		traceID = newID("tr")
	}
	name := meta.Name
	if name == "" {
		name = "未命名录制 " + time.Now().Format("15:04:05")
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	sess, ok := s.getLocked(id)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "会话不存在: " + id})
		return
	}
	record := Trace{ID: traceID, Name: name, CreatedAt: time.Now(), Payload: append(json.RawMessage(nil), raw...)}
	replaced := false
	for i := range sess.Traces {
		if sess.Traces[i].ID == traceID {
			record.CreatedAt = sess.Traces[i].CreatedAt
			sess.Traces[i] = record
			replaced = true
			break
		}
	}
	if !replaced {
		sess.Traces = append(sess.Traces, record)
	}
	sess.UpdatedAt = time.Now()
	s.persistLocked()
	writeJSON(w, http.StatusCreated, map[string]any{"ok": true, "traceId": traceID, "replaced": replaced})
}

func (s *Store) handleGetTrace(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	traceID := r.PathValue("tid")
	s.mu.Lock()
	defer s.mu.Unlock()
	sess, ok := s.getLocked(id)
	if !ok {
		writeJSON(w, http.StatusNotFound, map[string]string{"error": "会话不存在: " + id})
		return
	}
	for _, tr := range sess.Traces {
		if tr.ID == traceID {
			w.Header().Set("Content-Type", "application/json; charset=utf-8")
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write(tr.Payload)
			return
		}
	}
	writeJSON(w, http.StatusNotFound, map[string]string{"error": "轨迹不存在: " + traceID})
}

func healthHandler(w http.ResponseWriter, _ *http.Request) {
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"service": "dom-event-session",
		"version": "1.0.0",
		"time":    time.Now(),
	})
}
