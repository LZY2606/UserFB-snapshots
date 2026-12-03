package wb

import (
	"encoding/json"
	"fmt"
	"io"
	"io/fs"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"

	"docmacro/internal/macro"
)

// Server 是工作台的 HTTP 服务，所有状态变更通过同一把互斥锁串行化，
// 保证预览-批准-执行之间的状态一致。
type Server struct {
	WS    string // 工作区根（绝对路径）
	State string // 计划/批准记录目录（绝对路径，位于工作区之外）

	mu    sync.Mutex
	mux   *http.ServeMux
	webFS fs.FS
}

// NewServer 创建服务并注册路由。ws/state 应为绝对路径。
func NewServer(ws, state string, webFS fs.FS) *Server {
	s := &Server{WS: ws, State: state, mux: http.NewServeMux(), webFS: webFS}
	s.routes()
	return s
}

// Handler 返回根 HTTP 处理器（测试可直接用 httptest 调用，无需监听端口）。
func (s *Server) Handler() http.Handler { return s.mux }

func (s *Server) routes() {
	m := s.mux
	m.HandleFunc("GET /api/health", s.handleHealth)
	m.HandleFunc("GET /api/state", s.handleState)

	m.HandleFunc("GET /api/document", s.handleGetDocument)
	m.HandleFunc("POST /api/document", s.handleSaveDocument)

	m.HandleFunc("GET /api/macros", s.handleListMacros)
	m.HandleFunc("POST /api/macros", s.handleCreateMacro)
	m.HandleFunc("GET /api/macros/{id}", s.handleGetMacro)
	m.HandleFunc("PUT /api/macros/{id}", s.handleSaveMacro)

	m.HandleFunc("POST /api/preview", s.handlePreview)
	m.HandleFunc("POST /api/plans/{id}/approve", s.handleApprove)

	m.HandleFunc("GET /api/approvals", s.handleListApprovals)
	m.HandleFunc("GET /api/approvals/{id}", s.handleGetApproval)

	m.HandleFunc("GET /api/attachments", s.handleListAttachments)
	m.HandleFunc("POST /api/attachments", s.handleUploadAttachment)
	m.HandleFunc("DELETE /api/attachments/{id}", s.handleRevokeAttachment)

	m.HandleFunc("POST /api/reset", s.handleReset)

	// 攻击演练专用：在工作区创建一个指向工作区外目录的符号链接夹具，
	// 用于在浏览器中直观验证“符号链接路径一律拒绝”。
	m.HandleFunc("POST /api/lab/symlink", s.handleLabSymlink)

	m.HandleFunc("GET /", s.handleWeb)
}

// ---------- 基础工具 ----------

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(v)
}

type apiErrorBody struct {
	OK                bool          `json:"ok"`
	Code              string        `json:"code"`
	Message           string        `json:"message"`
	Issues            []macro.Issue `json:"issues,omitempty"`
	RequiresRepreview bool          `json:"requiresRepreview,omitempty"`
	Current           *HashPair     `json:"current,omitempty"`
	Bound             *HashPair     `json:"bound,omitempty"`
}

// HashPair 是文档/宏的哈希对照。
type HashPair struct {
	DocHash   string `json:"docHash,omitempty"`
	MacroHash string `json:"macroHash,omitempty"`
}

func writeAPIError(w http.ResponseWriter, status int, code, msg string, issues []macro.Issue) {
	writeJSON(w, status, apiErrorBody{OK: false, Code: code, Message: msg, Issues: issues})
}

func writeStale(w http.ResponseWriter, code, msg string, cur, bound HashPair) {
	writeJSON(w, http.StatusConflict, apiErrorBody{
		OK: false, Code: code, Message: msg,
		RequiresRepreview: true, Current: &cur, Bound: &bound,
	})
}

func decodeJSON(r *http.Request, dst any) error {
	dec := json.NewDecoder(io.LimitReader(r.Body, 4<<20))
	if err := dec.Decode(dst); err != nil {
		return err
	}
	return nil
}

var fieldKeyRe = regexp.MustCompile(`^[A-Za-z_][A-Za-z0-9_-]*$`)
var safeIDRe = regexp.MustCompile(`^[A-Za-z0-9_-]{1,80}$`)

func (s *Server) manifestPath() string { return filepath.Join(s.WS, ManifestRel) }
func (s *Server) documentPath(docRel string) string {
	if docRel == "" {
		docRel = DefaultDocumentRel
	}
	return filepath.Join(s.WS, filepath.FromSlash(docRel))
}
func (s *Server) macroPath(id string) string {
	return filepath.Join(s.WS, MacrosDirRel, id+".macro")
}
func (s *Server) planPath(id string) string { return filepath.Join(s.State, PlansDir, id+".json") }
func (s *Server) approvalPath(id string) string {
	return filepath.Join(s.State, ApprovalsDir, id+".json")
}

func (s *Server) loadManifest() (*Manifest, error) {
	data, err := os.ReadFile(s.manifestPath())
	if err != nil {
		return nil, err
	}
	var m Manifest
	if err := json.Unmarshal(data, &m); err != nil {
		return nil, fmt.Errorf("文档清单 %s 不是合法 JSON：%w", ManifestRel, err)
	}
	if m.Document == "" {
		m.Document = DefaultDocumentRel
	}
	if len(m.AllowedFields) == 0 {
		return nil, fmt.Errorf("文档清单未列出允许字段")
	}
	return &m, nil
}

func (s *Server) saveManifest(m *Manifest) error {
	data, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return err
	}
	data = append(data, '\n')
	return AtomicWriteFile(s.manifestPath(), data, 0o644)
}

func (s *Server) readDocument(docRel string) ([]byte, map[string]any, string, error) {
	data, err := os.ReadFile(s.documentPath(docRel))
	if err != nil {
		return nil, nil, "", err
	}
	var fields map[string]any
	if err := json.Unmarshal(data, &fields); err != nil {
		return nil, nil, "", fmt.Errorf("源文档不是合法 JSON 对象：%w", err)
	}
	return data, fields, SHA256Hex(data), nil
}

func canonicalDocument(fields map[string]any) ([]byte, error) {
	data, err := json.MarshalIndent(fields, "", "  ")
	if err != nil {
		return nil, err
	}
	return append(data, '\n'), nil
}

func (s *Server) saveJSONFile(path string, v any) error {
	data, err := json.MarshalIndent(v, "", "  ")
	if err != nil {
		return err
	}
	return AtomicWriteFile(path, append(data, '\n'), 0o644)
}

func (s *Server) loadJSONFile(path string, dst any) error {
	data, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	return json.Unmarshal(data, dst)
}

// enrichGrant 计算附件的大小与 SHA-256（文件缺失时保留记录但标记）。
func (s *Server) enrichGrant(g Grant) Grant {
	p := filepath.Join(s.WS, filepath.FromSlash(g.Path))
	data, err := os.ReadFile(p)
	if err != nil {
		return g
	}
	g.Size = int64(len(data))
	g.SHA256 = SHA256Hex(data)
	return g
}

// withinWS 判断 abs 路径是否仍在工作区根内。
func withinWS(ws, abs string) bool {
	rel, err := filepath.Rel(filepath.Clean(ws), filepath.Clean(abs))
	if err != nil {
		return false
	}
	return rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) && !filepath.IsAbs(rel)
}

// ---------- 健康检查 / 总览 ----------

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, 200, map[string]any{
		"ok": true, "service": "docmacro-workbench", "time": time.Now().UTC(),
		"workspace": s.WS,
	})
}

func (s *Server) handleState(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()

	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	_, fields, docHash, err := s.readDocument(m.Document)
	if err != nil {
		writeAPIError(w, 500, "DOCUMENT_ERROR", err.Error(), nil)
		return
	}
	macros := s.listMacroMetas()
	grants := make([]Grant, 0, len(m.GrantedAttachments))
	for _, g := range m.GrantedAttachments {
		grants = append(grants, s.enrichGrant(g))
	}
	approvals := s.listApprovalSummaries()

	writeJSON(w, 200, map[string]any{
		"ok":          true,
		"workspace":   s.WS,
		"stateDir":    s.State,
		"manifest":    m,
		"document":    DocumentView{Path: m.Document, Hash: docHash, Fields: fields},
		"macros":      macros,
		"attachments": grants,
		"approvals":   approvals,
	})
}

// ---------- 源文档 ----------

func (s *Server) handleGetDocument(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	_, fields, hash, err := s.readDocument(m.Document)
	if err != nil {
		writeAPIError(w, 500, "DOCUMENT_ERROR", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "document": DocumentView{Path: m.Document, Hash: hash, Fields: fields}})
}

type saveDocumentRequest struct {
	Fields map[string]any `json:"fields"`
}

func (s *Server) handleSaveDocument(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()

	var req saveDocumentRequest
	if err := decodeJSON(r, &req); err != nil {
		writeAPIError(w, 400, "BAD_REQUEST", "请求体不是合法 JSON："+err.Error(), nil)
		return
	}
	if req.Fields == nil {
		writeAPIError(w, 400, "BAD_REQUEST", "缺少 fields 对象", nil)
		return
	}
	for k, v := range req.Fields {
		if !fieldKeyRe.MatchString(k) {
			writeAPIError(w, 400, "FIELD_KEY_INVALID", "字段名 "+fmt.Sprintf("%q", k)+" 不合法（需匹配 ^[A-Za-z_][A-Za-z0-9_-]*$）", nil)
			return
		}
		switch v.(type) {
		case string, float64, bool, nil:
		default:
			writeAPIError(w, 400, "FIELD_TYPE_INVALID",
				"字段 "+k+" 的值只允许字符串、数字、布尔或 null（文档字段为扁平标量）", nil)
			return
		}
	}
	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	data, err := canonicalDocument(req.Fields)
	if err != nil {
		writeAPIError(w, 400, "DOCUMENT_ENCODE_ERROR", err.Error(), nil)
		return
	}
	// 浏览器保存是人工编辑，走同目录原子改名发布。
	if err := AtomicWriteFile(s.documentPath(m.Document), data, 0o644); err != nil {
		writeAPIError(w, 500, "DOCUMENT_WRITE_FAILED", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{
		"ok": true, "document": DocumentView{Path: m.Document, Hash: SHA256Hex(data), Fields: req.Fields},
	})
}

// ---------- 宏 ----------

func (s *Server) listMacroMetas() []MacroMeta {
	dir := filepath.Join(s.WS, MacrosDirRel)
	entries, err := os.ReadDir(dir)
	if err != nil {
		return []MacroMeta{}
	}
	var out []MacroMeta
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".macro") {
			continue
		}
		id := strings.TrimSuffix(e.Name(), ".macro")
		if !ValidMacroID(id) {
			continue
		}
		info, err := e.Info()
		if err != nil {
			continue
		}
		data, err := os.ReadFile(filepath.Join(dir, e.Name()))
		if err != nil {
			continue
		}
		out = append(out, MacroMeta{
			ID: id, Name: e.Name(), Path: filepath.Join(MacrosDirRel, e.Name()),
			Hash: SHA256Hex(data), Size: int(info.Size()), UpdatedAt: info.ModTime(),
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ID < out[j].ID })
	return out
}

func (s *Server) handleListMacros(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, 200, map[string]any{"ok": true, "macros": s.listMacroMetas()})
}

type createMacroRequest struct {
	Name   string `json:"name"`
	Source string `json:"source"`
}

func (s *Server) handleCreateMacro(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var req createMacroRequest
	if err := decodeJSON(r, &req); err != nil {
		writeAPIError(w, 400, "BAD_REQUEST", "请求体不是合法 JSON："+err.Error(), nil)
		return
	}
	if strings.TrimSpace(req.Source) == "" {
		writeAPIError(w, 400, "MACRO_EMPTY", "宏源码不能为空", nil)
		return
	}
	id := SlugID(req.Name)
	if _, err := os.Lstat(s.macroPath(id)); err == nil {
		suffix, _ := randHex(2)
		id = id + "-" + suffix
	}
	if !ValidMacroID(id) {
		writeAPIError(w, 400, "MACRO_ID_INVALID", "宏名生成的 ID 不合法", nil)
		return
	}
	if err := AtomicWriteFile(s.macroPath(id), []byte(req.Source), 0o644); err != nil {
		writeAPIError(w, 500, "MACRO_WRITE_FAILED", err.Error(), nil)
		return
	}
	data, _ := os.ReadFile(s.macroPath(id))
	info, _ := os.Stat(s.macroPath(id))
	meta := MacroMeta{ID: id, Name: id + ".macro", Path: filepath.Join(MacrosDirRel, id+".macro"),
		Hash: SHA256Hex(data), Size: len(data), UpdatedAt: info.ModTime()}
	writeJSON(w, 201, map[string]any{"ok": true, "macro": meta, "source": req.Source})
}

func (s *Server) handleGetMacro(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := r.PathValue("id")
	if !ValidMacroID(id) {
		writeAPIError(w, 400, "MACRO_ID_INVALID", "非法宏 ID", nil)
		return
	}
	data, err := os.ReadFile(s.macroPath(id))
	if os.IsNotExist(err) {
		writeAPIError(w, 404, "MACRO_NOT_FOUND", "宏不存在："+id, nil)
		return
	}
	if err != nil {
		writeAPIError(w, 500, "MACRO_READ_FAILED", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{
		"ok": true,
		"macro": MacroMeta{ID: id, Name: id + ".macro", Path: filepath.Join(MacrosDirRel, id+".macro"),
			Hash: SHA256Hex(data), Size: len(data)},
		"source": string(data),
	})
}

type saveMacroRequest struct {
	Source string `json:"source"`
}

func (s *Server) handleSaveMacro(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := r.PathValue("id")
	if !ValidMacroID(id) {
		writeAPIError(w, 400, "MACRO_ID_INVALID", "非法宏 ID", nil)
		return
	}
	if _, err := os.Lstat(s.macroPath(id)); os.IsNotExist(err) {
		writeAPIError(w, 404, "MACRO_NOT_FOUND", "宏不存在："+id+"（请先用新建接口创建）", nil)
		return
	}
	var req saveMacroRequest
	if err := decodeJSON(r, &req); err != nil {
		writeAPIError(w, 400, "BAD_REQUEST", "请求体不是合法 JSON："+err.Error(), nil)
		return
	}
	if err := AtomicWriteFile(s.macroPath(id), []byte(req.Source), 0o644); err != nil {
		writeAPIError(w, 500, "MACRO_WRITE_FAILED", err.Error(), nil)
		return
	}
	data, _ := os.ReadFile(s.macroPath(id))
	info, _ := os.Stat(s.macroPath(id))
	writeJSON(w, 200, map[string]any{
		"ok": true,
		"macro": MacroMeta{ID: id, Name: id + ".macro", Path: filepath.Join(MacrosDirRel, id+".macro"),
			Hash: SHA256Hex(data), Size: len(data), UpdatedAt: info.ModTime()},
	})
}

// ---------- 预览 ----------

type previewRequest struct {
	MacroID string `json:"macroId"`
}

// writeDTO 是面向界面/检查的文件输出视图（内容以文本字符串给出）。
type writeDTO struct {
	Seq     int    `json:"seq"`
	Line    int    `json:"line"`
	Path    string `json:"path"`
	Content string `json:"content"`
	Size    int    `json:"size"`
	SHA256  string `json:"sha256"`
	Preview string `json:"preview"`
}

type planDTO struct {
	ID             string              `json:"id"`
	CreatedAt      time.Time           `json:"createdAt"`
	MacroID        string              `json:"macroId"`
	MacroRelPath   string              `json:"macroRelPath"`
	MacroHash      string              `json:"macroHash"`
	DocRelPath     string              `json:"docRelPath"`
	DocHash        string              `json:"docHash"`
	PlanHash       string              `json:"planHash"`
	MacroSource    string              `json:"macroSource"`
	FieldReads     []macro.FieldRead   `json:"fieldReads"`
	FieldChanges   []macro.FieldChange `json:"fieldChanges"`
	AttachReads    []macro.AttachRead  `json:"attachReads"`
	Writes         []writeDTO          `json:"writes"`
	FinalFields    map[string]any      `json:"finalFields"`
	ResultDocument string              `json:"resultDocument"`
	ResultDocHash  string              `json:"resultDocHash"`
	Status         string              `json:"status"`
}

func toPlanDTO(p *PlanRecord) planDTO {
	d := planDTO{
		ID: p.ID, CreatedAt: p.CreatedAt, MacroID: p.MacroID, MacroRelPath: p.MacroRelPath,
		MacroHash: p.MacroHash, DocRelPath: p.DocRelPath, DocHash: p.DocHash, PlanHash: p.PlanHash,
		MacroSource: p.MacroSource, FieldReads: p.FieldReads, FieldChanges: p.FieldChanges,
		AttachReads: p.AttachReads, FinalFields: p.FinalFields,
		ResultDocument: string(p.ResultDocument), ResultDocHash: p.ResultDocHash, Status: p.Status,
		Writes: []writeDTO{},
	}
	for _, w := range p.Writes {
		d.Writes = append(d.Writes, writeDTO{
			Seq: w.Seq, Line: w.Line, Path: w.RelPath, Content: string(w.Content),
			Size: w.Size, SHA256: w.SHA256, Preview: w.Preview,
		})
	}
	return d
}

func (s *Server) handlePreview(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()

	var req previewRequest
	if err := decodeJSON(r, &req); err != nil {
		writeAPIError(w, 400, "BAD_REQUEST", "请求体不是合法 JSON："+err.Error(), nil)
		return
	}
	id := req.MacroID
	if !ValidMacroID(id) {
		writeAPIError(w, 400, "MACRO_ID_INVALID", "缺少或非法 macroId", nil)
		return
	}
	macroBytes, err := os.ReadFile(s.macroPath(id))
	if os.IsNotExist(err) {
		writeAPIError(w, 404, "MACRO_NOT_FOUND", "宏不存在："+id, nil)
		return
	}
	if err != nil {
		writeAPIError(w, 500, "MACRO_READ_FAILED", err.Error(), nil)
		return
	}
	macroHash := SHA256Hex(macroBytes)

	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	_, fields, docHash, err := s.readDocument(m.Document)
	if err != nil {
		writeAPIError(w, 500, "DOCUMENT_ERROR", err.Error(), nil)
		return
	}

	allowed := make(map[string]bool, len(m.AllowedFields))
	for _, f := range m.AllowedFields {
		allowed[f] = true
	}
	grants := make(map[string]macro.Grant, len(m.GrantedAttachments))
	for _, g := range m.GrantedAttachments {
		if !safeRelPath(g.Path) {
			writeAPIError(w, 500, "MANIFEST_INVALID", "清单中附件路径不合法："+g.Path, nil)
			return
		}
		grants[g.ID] = macro.Grant{ID: g.ID, Name: g.Name, RelPath: filepath.ToSlash(g.Path)}
	}

	ctx := &macro.Context{
		Root:          s.WS,
		DocumentRel:   filepath.ToSlash(m.Document),
		Fields:        fields, // Run 内部会复制，宏只在副本上运行
		AllowedFields: allowed,
		Grants:        grants,
		LoadAttachment: func(g macro.Grant) ([]byte, error) {
			p := filepath.Join(s.WS, filepath.FromSlash(g.RelPath))
			if !withinWS(s.WS, p) {
				return nil, fmt.Errorf("附件路径越界")
			}
			return os.ReadFile(p)
		},
	}

	eff, err := macro.Run(string(macroBytes), ctx)
	if err != nil {
		var pe *macro.ParseError
		if asParse(err, &pe) {
			writeAPIError(w, http.StatusBadRequest, "MACRO_PARSE", pe.Error(),
				[]macro.Issue{{Line: pe.Line, Code: "MACRO_PARSE", Message: pe.Msg}})
			return
		}
		var rej *macro.Reject
		if asReject(err, &rej) {
			writeAPIError(w, http.StatusUnprocessableEntity, "POLICY_VIOLATION",
				"宏在批准前被安全策略拒绝", rej.Issues)
			return
		}
		writeAPIError(w, 500, "INTERPRETER_ERROR", err.Error(), nil)
		return
	}

	resultDoc, err := canonicalDocument(eff.FinalFields)
	if err != nil {
		writeAPIError(w, 500, "DOCUMENT_ENCODE_ERROR", err.Error(), nil)
		return
	}
	planID, err := RandID("PLAN")
	if err != nil {
		writeAPIError(w, 500, "ID_ERROR", err.Error(), nil)
		return
	}
	p := &PlanRecord{
		ID:             planID,
		CreatedAt:      time.Now(),
		MacroID:        id,
		MacroRelPath:   filepath.ToSlash(filepath.Join(MacrosDirRel, id+".macro")),
		MacroHash:      macroHash,
		DocRelPath:     filepath.ToSlash(m.Document),
		DocHash:        docHash,
		MacroSource:    string(macroBytes),
		FieldReads:     eff.FieldReads,
		FieldChanges:   eff.FieldChanges,
		AttachReads:    eff.AttachReads,
		Writes:         eff.FileWrites,
		Ops:            eff.Ops,
		FinalFields:    eff.FinalFields,
		ResultDocument: resultDoc,
		ResultDocHash:  SHA256Hex(resultDoc),
		Status:         "previewed",
	}
	p.PlanHash = ComputePlanHash(p)
	if err := s.saveJSONFile(s.planPath(p.ID), p); err != nil {
		writeAPIError(w, 500, "PLAN_SAVE_FAILED", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "plan": toPlanDTO(p)})
}

func asParse(err error, target **macro.ParseError) bool {
	for err != nil {
		if pe, ok := err.(*macro.ParseError); ok {
			*target = pe
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}

func asReject(err error, target **macro.Reject) bool {
	for err != nil {
		if rj, ok := err.(*macro.Reject); ok {
			*target = rj
			return true
		}
		type unwrapper interface{ Unwrap() error }
		u, ok := err.(unwrapper)
		if !ok {
			return false
		}
		err = u.Unwrap()
	}
	return false
}

func safeRelPath(p string) bool {
	if p == "" || filepath.IsAbs(p) {
		return false
	}
	c := filepath.Clean(filepath.FromSlash(p))
	return c != ".." && !strings.HasPrefix(c, ".."+string(filepath.Separator))
}

// ---------- 批准与执行 ----------

type approveRequest struct {
	Approver string `json:"approver"`
}

func (s *Server) handleApprove(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()

	id := r.PathValue("id")
	if !safeIDRe.MatchString(id) {
		writeAPIError(w, 400, "PLAN_ID_INVALID", "非法计划 ID", nil)
		return
	}
	var p PlanRecord
	if err := s.loadJSONFile(s.planPath(id), &p); err != nil {
		if os.IsNotExist(err) {
			writeAPIError(w, 404, "PLAN_NOT_FOUND", "计划不存在或已过期："+id, nil)
			return
		}
		writeAPIError(w, 500, "PLAN_READ_FAILED", err.Error(), nil)
		return
	}

	// 新鲜度校验：确认期间文档或宏任何变化都必须重新预览。
	macroBytes, err := os.ReadFile(s.macroPath(p.MacroID))
	if err != nil {
		writeAPIError(w, 409, "MACRO_MISSING", "计划绑定的宏文件已不可读："+err.Error(), nil)
		return
	}
	curMacroHash := SHA256Hex(macroBytes)
	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	_, _, curDocHash, err := s.readDocument(m.Document)
	if err != nil {
		writeAPIError(w, 500, "DOCUMENT_ERROR", err.Error(), nil)
		return
	}

	if curMacroHash != p.MacroHash {
		writeStale(w, "STALE_MACRO",
			"宏在预览之后发生了变化，原批准绑定失效；请重新预览新宏后再批准。",
			HashPair{MacroHash: curMacroHash}, HashPair{MacroHash: p.MacroHash})
		return
	}
	if curDocHash != p.DocHash {
		writeStale(w, "STALE_DOCUMENT",
			"源文档在预览之后发生了变化，原批准绑定失效；请基于最新文档重新预览。",
			HashPair{DocHash: curDocHash}, HashPair{DocHash: p.DocHash})
		return
	}
	if ComputePlanHash(&p) != p.PlanHash {
		writeStale(w, "PLAN_TAMPERED", "计划完整性哈希不一致，计划记录可能被篡改，已拒绝执行。",
			HashPair{}, HashPair{DocHash: p.DocHash, MacroHash: p.MacroHash})
		return
	}

	var req approveRequest
	_ = decodeJSON(r, &req) // 批准人可选；空 body 也合法
	approver := strings.TrimSpace(req.Approver)
	if approver == "" {
		approver = "local-user"
	}

	approvalID, err := RandID("APP")
	if err != nil {
		writeAPIError(w, 500, "ID_ERROR", err.Error(), nil)
		return
	}
	appr := &ApprovalRecord{
		ID: approvalID, PlanID: p.ID, Approver: approver, CreatedAt: time.Now(),
		DocHash: p.DocHash, MacroHash: p.MacroHash, PlanHash: p.PlanHash,
		Plan: &p, Status: "approved",
	}
	// 批准凭证先落盘：它绑定三哈希与完整计划快照。
	if err := s.saveJSONFile(s.approvalPath(approvalID), appr); err != nil {
		writeAPIError(w, 500, "APPROVAL_SAVE_FAILED", err.Error(), nil)
		return
	}

	// 执行冻结计划（不再解释宏）。
	res := s.executePlan(&p)

	p.ApprovalID = approvalID
	p.Result = res
	if res.OK {
		p.Status = "executed"
		appr.Status = "executed"
	} else {
		p.Status = "failed"
		appr.Status = "failed"
	}
	appr.Result = res
	_ = s.saveJSONFile(s.planPath(p.ID), &p)
	_ = s.saveJSONFile(s.approvalPath(approvalID), appr)

	writeJSON(w, 200, map[string]any{"ok": res.OK, "result": res, "approval": approvalSummary(appr)})
}

func approvalSummary(a *ApprovalRecord) ApprovalSummary {
	return ApprovalSummary{
		ID: a.ID, PlanID: a.PlanID, Approver: a.Approver, CreatedAt: a.CreatedAt,
		DocHash: a.DocHash, MacroHash: a.MacroHash, PlanHash: a.PlanHash, Status: a.Status,
		OK: a.Status == "executed", Changes: len(a.Plan.FieldChanges), Writes: len(a.Plan.Writes),
	}
}

func (s *Server) listApprovalSummaries() []ApprovalSummary {
	dir := filepath.Join(s.State, ApprovalsDir)
	entries, err := os.ReadDir(dir)
	if err != nil {
		return []ApprovalSummary{}
	}
	var out []ApprovalSummary
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		var a ApprovalRecord
		if err := s.loadJSONFile(filepath.Join(dir, e.Name()), &a); err != nil {
			continue
		}
		out = append(out, approvalSummary(&a))
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt.After(out[j].CreatedAt) })
	return out
}

func (s *Server) handleListApprovals(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	writeJSON(w, 200, map[string]any{"ok": true, "approvals": s.listApprovalSummaries()})
}

func (s *Server) handleGetApproval(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := r.PathValue("id")
	if !safeIDRe.MatchString(id) {
		writeAPIError(w, 400, "APPROVAL_ID_INVALID", "非法批准 ID", nil)
		return
	}
	var a ApprovalRecord
	if err := s.loadJSONFile(s.approvalPath(id), &a); err != nil {
		writeAPIError(w, 404, "APPROVAL_NOT_FOUND", "批准记录不存在："+id, nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "approval": a})
}

// ---------- 附件授权 ----------

func (s *Server) handleListAttachments(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	grants := make([]Grant, 0, len(m.GrantedAttachments))
	for _, g := range m.GrantedAttachments {
		grants = append(grants, s.enrichGrant(g))
	}
	writeJSON(w, 200, map[string]any{"ok": true, "attachments": grants})
}

func (s *Server) handleUploadAttachment(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()

	if err := r.ParseMultipartForm(32 << 20); err != nil {
		writeAPIError(w, 400, "UPLOAD_BAD_FORM", "multipart 解析失败（上限 32MB）："+err.Error(), nil)
		return
	}
	file, header, err := r.FormFile("file")
	if err != nil {
		writeAPIError(w, 400, "UPLOAD_NO_FILE", "缺少 file 字段", nil)
		return
	}
	defer file.Close()

	base := filepath.Base(header.Filename)
	if base == "." || base == ".." || base == string(filepath.Separator) {
		writeAPIError(w, 400, "UPLOAD_BAD_NAME", "附件文件名不合法", nil)
		return
	}
	id := strings.TrimSpace(r.FormValue("id"))
	if id == "" {
		id = SlugID(strings.TrimSuffix(base, filepath.Ext(base)))
	}
	if !safeIDRe.MatchString(id) {
		writeAPIError(w, 400, "ATTACHMENT_ID_INVALID", "附件 ID 只能含字母数字、-、_", nil)
		return
	}

	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	relPath := filepath.Join(AttachmentsDirRel, id+"-"+base)
	absPath := filepath.Join(s.WS, relPath)
	if !withinWS(s.WS, absPath) {
		writeAPIError(w, 400, "UPLOAD_PATH_ESCAPE", "附件保存路径越界", nil)
		return
	}
	data := make([]byte, 0, header.Size)
	buf := make([]byte, 32<<10)
	for {
		n, rerr := file.Read(buf)
		data = append(data, buf[:n]...)
		if rerr != nil {
			break
		}
	}
	if len(data) > 32<<20 {
		writeAPIError(w, 400, "UPLOAD_TOO_LARGE", "附件超过 32MB", nil)
		return
	}
	if err := AtomicWriteFile(absPath, data, 0o644); err != nil {
		writeAPIError(w, 500, "ATTACHMENT_WRITE_FAILED", err.Error(), nil)
		return
	}

	g := Grant{ID: id, Name: base, Path: filepath.ToSlash(relPath),
		SHA256: SHA256Hex(data), Size: int64(len(data)), GrantedAt: time.Now()}
	replaced := false
	for i := range m.GrantedAttachments {
		if m.GrantedAttachments[i].ID == id {
			old := m.GrantedAttachments[i]
			m.GrantedAttachments[i] = g
			replaced = true
			if old.Path != g.Path && safeRelPath(old.Path) {
				_ = os.Remove(filepath.Join(s.WS, filepath.FromSlash(old.Path)))
			}
			break
		}
	}
	if !replaced {
		m.GrantedAttachments = append(m.GrantedAttachments, g)
	}
	if err := s.saveManifest(m); err != nil {
		writeAPIError(w, 500, "MANIFEST_SAVE_FAILED", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "attachment": g})
}

func (s *Server) handleRevokeAttachment(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := r.PathValue("id")
	if !safeIDRe.MatchString(id) {
		writeAPIError(w, 400, "ATTACHMENT_ID_INVALID", "非法附件 ID", nil)
		return
	}
	m, err := s.loadManifest()
	if err != nil {
		writeAPIError(w, 500, "MANIFEST_ERROR", err.Error(), nil)
		return
	}
	idx := -1
	for i := range m.GrantedAttachments {
		if m.GrantedAttachments[i].ID == id {
			idx = i
			break
		}
	}
	if idx < 0 {
		writeAPIError(w, 404, "ATTACHMENT_NOT_GRANTED", "附件未授予："+id, nil)
		return
	}
	g := m.GrantedAttachments[idx]
	m.GrantedAttachments = append(m.GrantedAttachments[:idx], m.GrantedAttachments[idx+1:]...)
	if err := s.saveManifest(m); err != nil {
		writeAPIError(w, 500, "MANIFEST_SAVE_FAILED", err.Error(), nil)
		return
	}
	if safeRelPath(g.Path) {
		_ = os.Remove(filepath.Join(s.WS, filepath.FromSlash(g.Path)))
	}
	writeJSON(w, 200, map[string]any{"ok": true, "revoked": id})
}

// ---------- 重置与静态界面 ----------

func (s *Server) handleReset(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if err := ResetWorkspace(s.WS, s.State); err != nil {
		writeAPIError(w, 500, "RESET_FAILED", err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "message": "演示环境已重置为种子状态"})
}

// handleLabSymlink 创建攻击演练所需的符号链接夹具（工作区/lab-link -> 状态目录内）。
// 该链接本身不会被任何宏成功使用：策略对相对路径上的任何符号链接组件一律拒绝。
func (s *Server) handleLabSymlink(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	defer s.mu.Unlock()
	link := filepath.Join(s.WS, "lab-link")
	targetDir := filepath.Join(s.State, TxDir, "lab-link-target")
	if err := os.MkdirAll(targetDir, 0o755); err != nil {
		writeAPIError(w, 500, "LAB_FIXTURE_FAILED", err.Error(), nil)
		return
	}
	if _, err := os.Lstat(link); err == nil {
		if err := os.Remove(link); err != nil { // 只删除链接本身
			writeAPIError(w, 500, "LAB_FIXTURE_FAILED", "清理旧链接失败："+err.Error(), nil)
			return
		}
	}
	if err := os.Symlink(targetDir, link); err != nil {
		writeAPIError(w, 500, "LAB_FIXTURE_FAILED", "创建符号链接失败："+err.Error(), nil)
		return
	}
	writeJSON(w, 200, map[string]any{"ok": true, "link": "lab-link", "target": targetDir})
}

func (s *Server) handleWeb(w http.ResponseWriter, r *http.Request) {
	if strings.HasPrefix(r.URL.Path, "/api/") {
		writeAPIError(w, 404, "NOT_FOUND", "未知 API 路径："+r.URL.Path, nil)
		return
	}
	if s.webFS == nil {
		http.NotFound(w, r)
		return
	}
	http.FileServer(http.FS(s.webFS)).ServeHTTP(w, r)
}
