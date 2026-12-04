package workbench

import (
	"encoding/json"
	"fmt"
	"io/fs"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// MacroInfo 是宏样例/宏文件信息。
type MacroInfo struct {
	Name   string `json:"name"`
	Ref    string `json:"ref"`
	Source string `json:"source"`
	SHA256 string `json:"sha256"`
	Bytes  int    `json:"bytes"`
}

// AttachState 是附件及授权状态。
type AttachState struct {
	AttachmentGrant
	Exists bool   `json:"exists"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256,omitempty"`
}

// FileInfo 是工作区文件浏览项。
type FileInfo struct {
	Path   string `json:"path"`
	Size   int64  `json:"size"`
	SHA256 string `json:"sha256,omitempty"`
}

// StateResponse 是 /api/state 的完整快照。
type StateResponse struct {
	Workspace   string            `json:"workspace"`
	Doc         *Document         `json:"doc"`
	DocHash     string            `json:"docHash"`
	Manifest    *Manifest         `json:"manifest"`
	Macros      []MacroInfo       `json:"macros"`
	Attachments []AttachState     `json:"attachments"`
	Files       []FileInfo        `json:"files"`
	Approvals   []ApprovalSummary `json:"approvals"`
	Audit       []AuditEntry      `json:"audit"`
}

// Server 持有 HTTP 依赖。
type Server struct {
	Svc   *Service
	WebFS fs.FS // 已定位到 static 目录
}

// NewServer 创建 HTTP 服务器（确保工作区已播种）。
func NewServer(workspace string, webStatic fs.FS) (*Server, error) {
	if err := EnsureWorkspace(workspace); err != nil {
		return nil, fmt.Errorf("初始化工作区失败：%w", err)
	}
	st, err := NewStore(workspace)
	if err != nil {
		return nil, err
	}
	return &Server{Svc: NewService(st), WebFS: webStatic}, nil
}

// Handler 组装路由。
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()

	mux.HandleFunc("GET /api/state", s.handleState)
	mux.HandleFunc("POST /api/doc/save", s.handleDocSave)
	mux.HandleFunc("POST /api/manifest/grant", s.handleGrant)
	mux.HandleFunc("POST /api/preview", s.handlePreview)
	mux.HandleFunc("POST /api/approve", s.handleApprove)
	mux.HandleFunc("POST /api/apply", s.handleApply)
	mux.HandleFunc("GET /api/file", s.handleFile)
	mux.HandleFunc("POST /api/reset", s.handleReset)
	mux.HandleFunc("POST /api/selftest", s.handleSelfTest)

	if s.WebFS != nil {
		fileServer := http.FileServer(http.FS(s.WebFS))
		mux.Handle("GET /static/", http.StripPrefix("/static/", fileServer))
		mux.HandleFunc("GET /", func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path != "/" {
				http.NotFound(w, r)
				return
			}
			b, err := fs.ReadFile(s.WebFS, "index.html")
			if err != nil {
				http.Error(w, "index.html 缺失", http.StatusInternalServerError)
				return
			}
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			_, _ = w.Write(b)
		})
	}
	return logRequests(mux)
}

func logRequests(h http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h.ServeHTTP(w, r)
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

func writeAPIError(w http.ResponseWriter, e *APIError) {
	writeJSON(w, e.Status, map[string]any{"error": e})
}

func decodeBody(w http.ResponseWriter, r *http.Request, v any) bool {
	r.Body = http.MaxBytesReader(w, r.Body, 2<<20)
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	if err := dec.Decode(v); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]any{"error": &APIError{
			Status: http.StatusBadRequest, Code: "BAD_REQUEST", Message: "请求 JSON 解析失败：" + err.Error(),
		}})
		return false
	}
	return true
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	st := s.Svc.Store
	doc, _, docHash, err := st.LoadDoc()
	if err != nil {
		writeJSON(w, 500, map[string]any{"error": &APIError{Status: 500, Code: "DOC_READ_FAILED", Message: err.Error()}})
		return
	}
	manifest, err := st.LoadManifest()
	if err != nil {
		writeJSON(w, 500, map[string]any{"error": &APIError{Status: 500, Code: "MANIFEST_READ_FAILED", Message: err.Error()}})
		return
	}

	resp := &StateResponse{
		Workspace: st.Root, Doc: doc, DocHash: docHash, Manifest: manifest,
		Macros:      s.listMacros(),
		Attachments: s.listAttachments(manifest),
		Files:       s.listFiles(),
		Approvals:   st.ListApprovals(20),
		Audit:       s.Svc.Audit.Tail(40),
	}
	writeJSON(w, 200, resp)
}

func (s *Server) listMacros() []MacroInfo {
	dir := s.Svc.Store.MacrosDir()
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil
	}
	var out []MacroInfo
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".macro") {
			continue
		}
		b, err := os.ReadFile(filepath.Join(dir, e.Name()))
		if err != nil {
			continue
		}
		out = append(out, MacroInfo{
			Name: e.Name(), Ref: "macros/" + e.Name(), Source: string(b),
			SHA256: HashBytes(b), Bytes: len(b),
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Name < out[j].Name })
	return out
}

func (s *Server) listAttachments(m *Manifest) []AttachState {
	var out []AttachState
	for _, g := range m.Attachments {
		a := AttachState{AttachmentGrant: g}
		if abs, rel, perr := ResolveSafePath(s.Svc.Store.Root, g.Path); perr == nil && rel == filepath.ToSlash(filepath.Clean(g.Path)) {
			if fi, err := os.Lstat(abs); err == nil && !fi.IsDir() {
				a.Exists = true
				a.Size = fi.Size()
				if b, err := os.ReadFile(abs); err == nil && len(b) < 2<<20 {
					a.SHA256 = HashBytes(b)
				}
			}
		}
		out = append(out, a)
	}
	return out
}

func (s *Server) listFiles() []FileInfo {
	root := s.Svc.Store.Root
	var out []FileInfo
	_ = filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		rel, rerr := filepath.Rel(root, path)
		if rerr != nil {
			return nil
		}
		relSlash := filepath.ToSlash(rel)
		if relSlash == ".workbench" || strings.HasPrefix(relSlash, ".workbench/") {
			if d.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		if d.IsDir() {
			return nil
		}
		fi, err := d.Info()
		if err != nil {
			return nil
		}
		info := FileInfo{Path: relSlash, Size: fi.Size()}
		if fi.Size() <= 1<<20 {
			if b, rerr := os.ReadFile(path); rerr == nil {
				info.SHA256 = HashBytes(b)
			}
		}
		out = append(out, info)
		return nil
	})
	sort.Slice(out, func(i, j int) bool { return out[i].Path < out[j].Path })
	return out
}

type docSaveRequest struct {
	Fields []Field `json:"fields"`
}

func (s *Server) handleDocSave(w http.ResponseWriter, r *http.Request) {
	var req docSaveRequest
	if !decodeBody(w, r, &req) {
		return
	}
	doc, _, _, err := s.Svc.Store.LoadDoc()
	if err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "DOC_READ_FAILED", Message: err.Error()})
		return
	}
	for _, f := range req.Fields {
		if strings.TrimSpace(f.Key) == "" {
			writeAPIError(w, &APIError{Status: 400, Code: "BAD_FIELD", Message: "字段名不能为空"})
			return
		}
	}
	doc.Fields = req.Fields
	hash, err := s.Svc.Store.SaveDoc(doc)
	if err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "DOC_SAVE_FAILED", Message: err.Error()})
		return
	}
	s.Svc.Audit.Append(AuditEntry{Event: "doc_saved", Detail: "浏览器保存源文档", Fields: map[string]any{"docHash": hash}})
	writeJSON(w, 200, map[string]any{"ok": true, "doc": doc, "docHash": hash})
}

type grantRequest struct {
	ID      string `json:"id"`
	Path    string `json:"path"`
	Granted bool   `json:"granted"`
}

func (s *Server) handleGrant(w http.ResponseWriter, r *http.Request) {
	var req grantRequest
	if !decodeBody(w, r, &req) {
		return
	}
	m, err := s.Svc.Store.LoadManifest()
	if err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "MANIFEST_READ_FAILED", Message: err.Error()})
		return
	}
	found := false
	for i := range m.Attachments {
		if m.Attachments[i].ID == req.ID || (req.Path != "" && m.Attachments[i].Path == req.Path) {
			m.Attachments[i].Granted = req.Granted
			found = true
			break
		}
	}
	if !found {
		writeAPIError(w, &APIError{Status: 404, Code: "ATTACHMENT_NOT_FOUND", Message: "清单中没有该附件"})
		return
	}
	if err := s.Svc.Store.SaveManifest(m); err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "MANIFEST_SAVE_FAILED", Message: err.Error()})
		return
	}
	s.Svc.Audit.Append(AuditEntry{Event: "grant_changed", Detail: fmt.Sprintf("附件 %s 授予状态改为 %v", req.ID, req.Granted)})
	writeJSON(w, 200, map[string]any{"ok": true, "manifest": m})
}

func (s *Server) handlePreview(w http.ResponseWriter, r *http.Request) {
	var req PreviewRequest
	if !decodeBody(w, r, &req) {
		return
	}
	if strings.TrimSpace(req.Macro) == "" {
		writeAPIError(w, &APIError{Status: 400, Code: "EMPTY_MACRO", Message: "宏内容为空"})
		return
	}
	res := s.Svc.Preview(req)
	writeJSON(w, 200, res)
}

type approveRequest struct {
	PreviewID string `json:"previewId"`
	Macro     string `json:"macro"`
}

func (s *Server) handleApprove(w http.ResponseWriter, r *http.Request) {
	var req approveRequest
	if !decodeBody(w, r, &req) {
		return
	}
	rec, apiErr := s.Svc.Approve(req.PreviewID, req.Macro)
	if apiErr != nil {
		writeAPIError(w, apiErr)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "approval": rec})
}

type applyRequest struct {
	ApprovalID string `json:"approvalId"`
}

func (s *Server) handleApply(w http.ResponseWriter, r *http.Request) {
	var req applyRequest
	if !decodeBody(w, r, &req) {
		return
	}
	rep, apiErr := s.Svc.Apply(req.ApprovalID)
	if apiErr != nil {
		writeAPIError(w, apiErr)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": rep.OK, "report": rep})
}

func (s *Server) handleFile(w http.ResponseWriter, r *http.Request) {
	rel := r.URL.Query().Get("path")
	abs, cleanRel, perr := ResolveSafePath(s.Svc.Store.Root, rel)
	if perr != nil {
		writeAPIError(w, &APIError{Status: 400, Code: perr.Code, Message: perr.Message})
		return
	}
	fi, err := os.Lstat(abs)
	if err != nil {
		writeAPIError(w, &APIError{Status: 404, Code: "FILE_NOT_FOUND", Message: "文件不存在：" + cleanRel})
		return
	}
	if fi.IsDir() {
		writeAPIError(w, &APIError{Status: 400, Code: "IS_DIR", Message: "这是目录"})
		return
	}
	b, err := os.ReadFile(abs)
	if err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "FILE_READ_FAILED", Message: err.Error()})
		return
	}
	truncated := false
	const maxView = 512 * 1024
	if len(b) > maxView {
		b = b[:maxView]
		truncated = true
	}
	writeJSON(w, 200, map[string]any{
		"path": cleanRel, "content": string(b), "sha256": HashBytes(b),
		"size": fi.Size(), "truncated": truncated,
	})
}

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	if err := SeedWorkspace(s.Svc.Store.Root, SeedOptions{Force: true}); err != nil {
		writeAPIError(w, &APIError{Status: 500, Code: "RESET_FAILED", Message: err.Error()})
		return
	}
	// 重置后清空内存预览会话。
	s.Svc.mu.Lock()
	s.Svc.sessions = map[string]*previewSession{}
	s.Svc.mu.Unlock()
	s.Svc.Audit.Append(AuditEntry{Event: "workspace_reset", Detail: "演示工作区已重置为种子状态"})
	s.handleState(w, r)
}

func (s *Server) handleSelfTest(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, 200, map[string]any{"ok": true, "items": RunAttackSuite()})
}
