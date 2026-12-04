package workbench

import (
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
	"time"

	"macrobench/internal/macro"
)

// PreviewRequest 是浏览器提交的预览请求。
type PreviewRequest struct {
	Macro    string `json:"macro"`
	MacroRef string `json:"macroRef,omitempty"` // 工作区相对路径（来自宏文件样例时携带）
}

// PreviewResult 是预览结果。OK=false 时 Error 为解释错误或 Violations 为策略拒绝。
type PreviewResult struct {
	OK         bool         `json:"ok"`
	PreviewID  string       `json:"previewId,omitempty"`
	DocHash    string       `json:"docHash"`
	MacroHash  string       `json:"macroHash"`
	MacroRef   string       `json:"macroRef,omitempty"`
	FileBacked bool         `json:"fileBacked"`
	PlanHash   string       `json:"planHash,omitempty"`
	Plan       *Plan        `json:"plan,omitempty"`
	Violations []Violation  `json:"violations,omitempty"`
	Error      *macro.Error `json:"error,omitempty"`
}

// APIError 是面向 HTTP/CLI 的结构化错误。
type APIError struct {
	Status  int    `json:"-"`
	Code    string `json:"code"`
	Message string `json:"message"`
}

func (e *APIError) Error() string { return e.Message }

type previewSession struct {
	ID          string
	MacroSource string
	MacroHash   string
	MacroRef    string
	FileBacked  bool
	DocHash     string
	Plan        *Plan
	CreatedAt   time.Time
}

// Service 是工作台核心服务：预览会话、批准、执行编排。
type Service struct {
	Store *Store
	Audit *AuditLog

	mu       sync.Mutex
	sessions map[string]*previewSession
}

// NewService 创建服务。
func NewService(st *Store) *Service {
	return &Service{
		Store:    st,
		Audit:    NewAuditLog(st.AuditPath()),
		sessions: map[string]*previewSession{},
	}
}

// ResolveAttachment 实现 macro.AttachmentResolver：
// 附件必须在文档清单中登记、granted=true、路径通过严格路径策略且为普通文件。
func (s *Service) ResolveAttachment(id string) (macro.AttachmentInfo, error) {
	m, err := s.Store.LoadManifest()
	if err != nil {
		return macro.AttachmentInfo{}, fmt.Errorf("无法读取文档清单：%w", err)
	}
	var grant *AttachmentGrant
	for i := range m.Attachments {
		if m.Attachments[i].ID == id {
			grant = &m.Attachments[i]
			break
		}
	}
	refInput := filepath.ToSlash(filepath.Clean(filepath.FromSlash(id)))
	if grant == nil {
		for i := range m.Attachments {
			if filepath.ToSlash(filepath.Clean(filepath.FromSlash(m.Attachments[i].Path))) == refInput {
				grant = &m.Attachments[i]
				break
			}
		}
	}
	if grant == nil {
		return macro.AttachmentInfo{}, fmt.Errorf("附件 %q 未在文档清单中登记，禁止引用", id)
	}
	if !grant.Granted {
		return macro.AttachmentInfo{}, fmt.Errorf("附件 %q（%s）未被授予访问权限，引用在批准前拒绝", grant.ID, grant.Path)
	}
	abs, cleanRel, perr := ResolveSafePath(s.Store.Root, grant.Path)
	if perr != nil {
		return macro.AttachmentInfo{}, fmt.Errorf("附件路径校验失败：%s", perr.Message)
	}
	fi, err := os.Lstat(abs)
	if err != nil {
		if os.IsNotExist(err) {
			return macro.AttachmentInfo{}, fmt.Errorf("已授权附件 %s 不存在", cleanRel)
		}
		return macro.AttachmentInfo{}, err
	}
	if fi.Mode()&os.ModeSymlink != 0 || !fi.Mode().IsRegular() {
		return macro.AttachmentInfo{}, fmt.Errorf("附件 %s 不是普通文件（符号链接一律拒绝）", cleanRel)
	}
	b, err := os.ReadFile(abs)
	if err != nil {
		return macro.AttachmentInfo{}, err
	}
	return macro.AttachmentInfo{
		Ref: cleanRel, Content: string(b), SHA256: HashBytes(b), Bytes: len(b),
	}, nil
}

// Preview 在源文档副本上解释宏并构建精确计划；任何安全违规都使结果 OK=false。
func (s *Service) Preview(req PreviewRequest) *PreviewResult {
	res := &PreviewResult{MacroHash: HashString(req.Macro)}

	doc, _, docHash, err := s.Store.LoadDoc()
	if err != nil {
		res.Error = &macro.Error{Msg: "读取源文档失败：" + err.Error()}
		return res
	}
	res.DocHash = docHash

	// 宏来源文件（样例）的调包检测：仅当提交源码与磁盘文件一致时标记 FileBacked。
	if req.MacroRef != "" {
		if abs, rel, perr := ResolveSafePath(s.Store.Root, req.MacroRef); perr == nil {
			res.MacroRef = rel
			if b, rerr := os.ReadFile(abs); rerr == nil && HashBytes(b) == res.MacroHash {
				res.FileBacked = true
			}
		}
	}

	stmts, perr := macro.Parse(req.Macro)
	if perr != nil {
		res.Error = perr
		s.Audit.Append(AuditEntry{Event: "preview_rejected", Detail: perr.Error(), Fields: map[string]any{
			"macroHash": res.MacroHash, "line": perr.Line,
		}})
		return res
	}

	manifest, merr := s.Store.LoadManifest()
	if merr != nil {
		res.Error = &macro.Error{Msg: "读取文档清单失败：" + merr.Error()}
		return res
	}
	allowed := make(map[string]bool, len(manifest.Fields))
	for _, f := range manifest.Fields {
		allowed[f] = true
	}

	effect, eerr := macro.Evaluate(stmts, &macro.Env{
		Fields:        doc.FieldMap(),
		AllowedFields: allowed,
		Attachments:   s,
	})
	if eerr != nil {
		res.Error = eerr
		s.Audit.Append(AuditEntry{Event: "preview_rejected", Detail: eerr.Error(), Fields: map[string]any{
			"macroHash": res.MacroHash, "line": eerr.Line,
		}})
		return res
	}

	plan, violations := s.buildPlan(doc, effect, docHash, manifest.Document)
	res.Plan = plan
	if len(violations) > 0 {
		res.Violations = violations
		s.Audit.Append(AuditEntry{Event: "preview_blocked", Detail: fmt.Sprintf("%d 项策略违规", len(violations)), Fields: map[string]any{
			"macroHash": res.MacroHash, "docHash": docHash, "codes": violationCodes(violations),
		}})
		return res
	}

	res.OK = true
	res.PlanHash = PlanHash(plan)
	id := NewID("pv_")
	s.mu.Lock()
	s.sessions[id] = &previewSession{
		ID: id, MacroSource: req.Macro, MacroHash: res.MacroHash,
		MacroRef: res.MacroRef, FileBacked: res.FileBacked, DocHash: docHash,
		Plan: plan, CreatedAt: time.Now().UTC(),
	}
	s.mu.Unlock()
	res.PreviewID = id
	s.Audit.Append(AuditEntry{Event: "preview_ok", PreviewID: id, Detail: fmt.Sprintf(
		"字段步骤 %d，文件输出 %d，附件 %d", len(plan.FieldSteps), len(plan.FileWrites), len(plan.Attachments)),
		Fields: map[string]any{"docHash": docHash, "macroHash": res.MacroHash, "planHash": res.PlanHash}})
	return res
}

func violationCodes(vs []Violation) []string {
	codes := make([]string, 0, len(vs))
	for _, v := range vs {
		codes = append(codes, v.Code)
	}
	return codes
}

// buildPlan 把解释效果落成具体计划，并对每个文件输出做策略校验。
func (s *Service) buildPlan(doc *Document, effect *macro.Effect, docHash, docRel string) (*Plan, []Violation) {
	plan := &Plan{
		Version:         1,
		DocPath:         docRel,
		DocBeforeSHA256: docHash,
		DirectiveCount:  effect.DirectiveCount,
	}

	// 字段：有序步骤 + 聚合旧->新。
	final := doc.FieldMap()
	for _, fs := range effect.Sets {
		plan.FieldSteps = append(plan.FieldSteps, FieldStep{Line: fs.Line, Key: fs.Key, Value: fs.Value})
		final[fs.Key] = fs.Value
	}
	oldMap := doc.FieldMap()
	seen := map[string]bool{}
	for _, fs := range effect.Sets {
		if seen[fs.Key] {
			continue
		}
		seen[fs.Key] = true
		old := oldMap[fs.Key]
		nv := final[fs.Key]
		plan.FieldChanges = append(plan.FieldChanges, FieldChange{Key: fs.Key, Old: old, New: nv, Changed: old != nv || !fieldExists(doc, fs.Key)})
	}

	// 发布用的完整新文档字节（与 SaveDoc 同一序列化函数，保证原子发布的就是计划内容）。
	newDoc := &Document{ID: doc.ID, Name: doc.Name}
	emitted := map[string]bool{}
	for _, f := range doc.Fields {
		newDoc.Fields = append(newDoc.Fields, Field{Key: f.Key, Value: final[f.Key]})
		emitted[f.Key] = true
	}
	for _, fs := range effect.Sets {
		if !emitted[fs.Key] {
			newDoc.Fields = append(newDoc.Fields, Field{Key: fs.Key, Value: final[fs.Key]})
			emitted[fs.Key] = true
		}
	}
	docAfter, err := MarshalDoc(newDoc)
	if err != nil {
		// 文档结构均为字符串，不可能失败。
		panic(err)
	}
	plan.DocAfterContent = string(docAfter)
	plan.DocAfterSHA256 = HashBytes(docAfter)

	// 附件证据。
	for _, u := range effect.Attachments {
		plan.Attachments = append(plan.Attachments, AttachmentUse{ID: u.ID, Ref: u.Ref, SHA256: u.SHA256, Bytes: u.Bytes})
	}

	// 文件输出：逐项路径策略 + 新文件策略 + 源文档保护。
	docAbs := s.Store.DocPath()
	var violations []Violation
	for i, w := range effect.Writes {
		pf := PlannedFile{Index: i, Line: w.Line, RequestedPath: w.Path, Content: w.Content, Bytes: len(w.Content)}
		abs, cleanRel, perr := ResolveSafePath(s.Store.Root, w.Path)
		if perr != nil {
			violations = append(violations, Violation{Code: perr.Code, Line: w.Line, Path: w.Path, Message: perr.Message})
			plan.FileWrites = append(plan.FileWrites, pf)
			continue
		}
		pf.Path = cleanRel
		pf.AfterSHA256 = HashString(w.Content)

		if IsProtectedInternalRel(cleanRel) {
			violations = append(violations, Violation{Code: CodePathProtected, Line: w.Line, Path: cleanRel,
				Message: "禁止写入工作台内部状态目录 .workbench（批准记录、审计与备份均受保护）"})
		}
		if SamePath(abs, docAbs) {
			violations = append(violations, Violation{Code: CodePathIsDocument, Line: w.Line, Path: cleanRel,
				Message: fmt.Sprintf("输出路径归一化后指向源文档 %s；禁止用宏输出覆盖源文档", docRel)})
		}
		if fi, statErr := os.Lstat(abs); statErr == nil {
			pf.Existed = true
			if fi.Mode()&os.ModeSymlink != 0 {
				violations = append(violations, Violation{Code: CodePathSymlink, Line: w.Line, Path: cleanRel,
					Message: "目标是符号链接，符号链接路径一律拒绝"})
			} else {
				pf.BeforeSHA256 = HashBytes(mustReadFile(abs))
				violations = append(violations, Violation{Code: CodePathExists, Line: w.Line, Path: cleanRel,
					Message: "目标文件已存在；write 指令只允许创建新文件，避免覆盖任何已有文件"})
			}
		}
		plan.FileWrites = append(plan.FileWrites, pf)
	}
	return plan, violations
}

func fieldExists(d *Document, key string) bool {
	for _, f := range d.Fields {
		if f.Key == key {
			return true
		}
	}
	return false
}

func mustReadFile(path string) []byte {
	b, err := os.ReadFile(path)
	if err != nil {
		return nil
	}
	return b
}

// Approve 校验预览会话与当前状态，创建绑定三哈希与完整计划的批准记录。
func (s *Service) Approve(previewID, macroSource string) (*ApprovalRecord, *APIError) {
	s.mu.Lock()
	sess, ok := s.sessions[previewID]
	s.mu.Unlock()
	if !ok {
		return nil, &APIError{Status: 404, Code: "SESSION_NOT_FOUND", Message: "预览会话不存在或已失效，请重新预览"}
	}
	if time.Since(sess.CreatedAt) > 30*time.Minute {
		s.mu.Lock()
		delete(s.sessions, previewID)
		s.mu.Unlock()
		return nil, &APIError{Status: 410, Code: "SESSION_EXPIRED", Message: "预览会话超过 30 分钟，请重新预览"}
	}
	if HashString(macroSource) != sess.MacroHash {
		return nil, &APIError{Status: 409, Code: "MACRO_CHANGED",
			Message: "宏源码在预览之后被修改，宏哈希不一致；必须重新预览后才能批准"}
	}
	_, _, docHash, err := s.Store.LoadDoc()
	if err != nil {
		return nil, &APIError{Status: 500, Code: "DOC_READ_FAILED", Message: "读取源文档失败：" + err.Error()}
	}
	if docHash != sess.DocHash {
		return nil, &APIError{Status: 409, Code: "DOC_CHANGED",
			Message: "源文档在预览之后被修改，文档哈希不一致；必须重新预览"}
	}
	if sess.FileBacked && sess.MacroRef != "" {
		abs := filepath.Join(s.Store.Root, sess.MacroRef)
		b, rerr := os.ReadFile(abs)
		if rerr != nil || HashBytes(b) != sess.MacroHash {
			return nil, &APIError{Status: 409, Code: "MACRO_FILE_CHANGED",
				Message: "宏文件在预览之后被替换或修改，宏哈希不一致；必须重新预览"}
		}
	}

	rec := &ApprovalRecord{
		ID:         NewID("ap_"),
		CreatedAt:  time.Now().UTC(),
		Status:     StatusApproved,
		MacroRef:   sess.MacroRef,
		FileBacked: sess.FileBacked,
		DocHash:    sess.DocHash,
		MacroHash:  sess.MacroHash,
		PlanHash:   PlanHash(sess.Plan),
		PreviewID:  sess.ID,
		Plan:       sess.Plan,
	}
	if err := s.Store.SaveApproval(rec); err != nil {
		return nil, &APIError{Status: 500, Code: "APPROVAL_SAVE_FAILED", Message: "批准记录持久化失败：" + err.Error()}
	}
	s.Audit.Append(AuditEntry{Event: "approved", ApprovalID: rec.ID, PreviewID: rec.PreviewID,
		Detail: "批准绑定文档哈希、宏哈希与完整计划哈希",
		Fields: map[string]any{"docHash": rec.DocHash, "macroHash": rec.MacroHash, "planHash": rec.PlanHash}})
	return rec, nil
}

// Apply 校验批准绑定的当前状态后，只执行冻结计划（不再解析宏）。
func (s *Service) Apply(approvalID string) (*ApplyReport, *APIError) {
	rec, err := s.Store.LoadApproval(approvalID)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return nil, &APIError{Status: 404, Code: "APPROVAL_NOT_FOUND", Message: "批准记录不存在：" + approvalID}
		}
		return nil, &APIError{Status: 500, Code: "APPROVAL_READ_FAILED", Message: err.Error()}
	}
	if rec.Status == StatusApplied {
		return nil, &APIError{Status: 409, Code: "APPROVAL_USED", Message: "该批准已经执行过；如需再次执行请重新预览并批准"}
	}

	// 执行前再次核对绑定哈希：确认期间（或批准之后）文档/宏变化都使批准失效。
	_, _, docHash, derr := s.Store.LoadDoc()
	if derr != nil {
		return nil, &APIError{Status: 500, Code: "DOC_READ_FAILED", Message: derr.Error()}
	}
	if docHash != rec.DocHash {
		s.Audit.Append(AuditEntry{Event: "apply_blocked", ApprovalID: rec.ID, Detail: "执行时文档哈希与批准绑定不一致",
			Fields: map[string]any{"bound": rec.DocHash, "current": docHash}})
		return nil, &APIError{Status: 409, Code: "DOC_CHANGED",
			Message: "源文档在批准后发生变化（文档哈希不一致），批准失效；请基于当前文档重新预览"}
	}
	if rec.FileBacked && rec.MacroRef != "" {
		abs := filepath.Join(s.Store.Root, rec.MacroRef)
		b, rerr := os.ReadFile(abs)
		if rerr != nil || HashBytes(b) != rec.MacroHash {
			s.Audit.Append(AuditEntry{Event: "apply_blocked", ApprovalID: rec.ID, Detail: "执行时宏文件哈希与批准绑定不一致"})
			return nil, &APIError{Status: 409, Code: "MACRO_CHANGED",
				Message: "宏在批准后被修改（宏哈希不一致），批准失效；执行器不会运行改后的宏，请重新预览"}
		}
	}

	// 对冻结计划做最后一次策略复核（防御纵深；计划本身已哈希绑定）。
	if vs := ValidateFrozenPlan(s.Store, rec.Plan); len(vs) > 0 {
		msg := ""
		for _, v := range vs {
			msg += "[" + v.Code + "] " + v.Message + "；"
		}
		s.Audit.Append(AuditEntry{Event: "apply_blocked", ApprovalID: rec.ID, Detail: "冻结计划复核未通过: " + msg})
		return nil, &APIError{Status: 422, Code: "PLAN_INVALID", Message: "冻结计划未通过安全复核：" + msg}
	}

	applier := NewApplier(s.Store, s.Audit)
	rep, aerr := applier.Apply(rec)
	if aerr != nil {
		return nil, &APIError{Status: 500, Code: "APPLY_FAILED", Message: aerr.Error()}
	}
	rec.Report = rep
	if rep.OK {
		rec.Status = StatusApplied
		now := time.Now().UTC()
		rec.AppliedAt = &now
		rec.LastError = ""
		s.Audit.Append(AuditEntry{Event: "applied", ApprovalID: rec.ID,
			Detail: fmt.Sprintf("事务提交成功：%d 个文件输出 + 文档原子发布", len(rep.Steps)-1),
			Fields: map[string]any{"steps": len(rep.Steps)}})
	} else {
		rec.Status = StatusApplyFailed
		rec.LastError = rep.Error
		s.Audit.Append(AuditEntry{Event: "apply_rolled_back", ApprovalID: rec.ID,
			Detail: "执行失败并已回滚，未发布半份修改：" + rep.Error,
			Fields: map[string]any{"rollback": rep.Rollback}})
	}
	if serr := s.Store.SaveApproval(rec); serr != nil {
		// 执行本身已完成/回滚；记录持久化失败只影响界面状态。
		s.Audit.Append(AuditEntry{Event: "approval_save_failed", ApprovalID: rec.ID, Detail: serr.Error()})
	}
	return rep, nil
}

// ValidateFrozenPlan 对已批准计划重新执行纯策略校验（不含解释）。
func ValidateFrozenPlan(st *Store, p *Plan) []Violation {
	var vs []Violation
	docAbs := st.DocPath()
	for _, f := range p.FileWrites {
		abs, cleanRel, perr := ResolveSafePath(st.Root, f.Path)
		if perr != nil {
			vs = append(vs, Violation{Code: perr.Code, Line: f.Line, Path: f.Path, Message: perr.Message})
			continue
		}
		if IsProtectedInternalRel(cleanRel) {
			vs = append(vs, Violation{Code: CodePathProtected, Line: f.Line, Path: cleanRel, Message: "写入 .workbench 内部目录"})
		}
		if SamePath(abs, docAbs) {
			vs = append(vs, Violation{Code: CodePathIsDocument, Line: f.Line, Path: cleanRel, Message: "输出指向源文档"})
		}
		if fi, err := os.Lstat(abs); err == nil {
			if fi.Mode()&os.ModeSymlink != 0 {
				vs = append(vs, Violation{Code: CodePathSymlink, Line: f.Line, Path: cleanRel, Message: "目标是符号链接"})
			} else {
				vs = append(vs, Violation{Code: CodePathExists, Line: f.Line, Path: cleanRel, Message: "目标已存在，write 仅限新文件"})
			}
		}
	}
	return vs
}

// MarshalJSONForLog 辅助：把任意结构序列化（自检报告用）。
func MustJSON(v any) string {
	b, err := json.Marshal(v)
	if err != nil {
		return ""
	}
	return string(b)
}
