package wb

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"time"

	"docmacro/internal/macro"
)

// Grant 是文档清单中列出的已授予附件权限。
type Grant struct {
	ID        string    `json:"id"`
	Name      string    `json:"name"`
	Path      string    `json:"path"` // 相对工作区根，如 attachments/customers.csv
	SHA256    string    `json:"sha256,omitempty"`
	Size      int64     `json:"size,omitempty"`
	GrantedAt time.Time `json:"grantedAt,omitempty"`
}

// Manifest 是“文档清单”：列出源文档路径、宏允许读写的字段、已授予附件。
type Manifest struct {
	Version            int      `json:"version"`
	Document           string   `json:"document"`
	AllowedFields      []string `json:"allowedFields"`
	GrantedAttachments []Grant  `json:"grantedAttachments"`
}

// MacroMeta 是宏文件的列表元信息。
type MacroMeta struct {
	ID        string    `json:"id"`
	Name      string    `json:"name"`
	Path      string    `json:"path"`
	Hash      string    `json:"hash"`
	Size      int       `json:"size"`
	UpdatedAt time.Time `json:"updatedAt"`
}

// DocumentView 是源文档的 API 视图。
type DocumentView struct {
	Path   string         `json:"path"`
	Hash   string         `json:"hash"`
	Fields map[string]any `json:"fields"`
}

// PlanRecord 是一次预览的完整冻结计划（服务端持久化）。
// 批准后执行的就是这份记录里的 Ops / Writes / ResultDocument，
// 执行路径不会再读取或解释宏源码。
type PlanRecord struct {
	ID        string    `json:"id"`
	CreatedAt time.Time `json:"createdAt"`

	MacroID      string `json:"macroId"`
	MacroRelPath string `json:"macroRelPath"`
	MacroHash    string `json:"macroHash"`

	DocRelPath string `json:"docRelPath"`
	DocHash    string `json:"docHash"`

	PlanHash string `json:"planHash"`

	// MacroSource 仅用于审计/界面回看；执行不使用它。
	MacroSource string `json:"macroSource"`

	// 完整效果计划（逐项）。
	FieldReads   []macro.FieldRead   `json:"fieldReads"`
	FieldChanges []macro.FieldChange `json:"fieldChanges"`
	AttachReads  []macro.AttachRead  `json:"attachReads"`
	Writes       []macro.FileWrite   `json:"writes"`
	Ops          []macro.Op          `json:"ops"`

	// FinalFields 是计划执行后文档应有的字段；ResultDocument 是将原子发布的
	// 规范 JSON 字节（与预览界面展示的结果文档一致）。
	FinalFields    map[string]any `json:"finalFields"`
	ResultDocument []byte         `json:"resultDocument"`
	ResultDocHash  string         `json:"resultDocHash"`

	Status     string      `json:"status"` // previewed | approved | executed | failed
	ApprovalID string      `json:"approvalId,omitempty"`
	Result     *ExecResult `json:"result,omitempty"`
}

// planHashPayload 是计算 planHash 的规范载荷：覆盖源文档/宏哈希与完整效果。
// 结构体字段顺序固定、切片顺序固定，json.Marshal 是确定性的。
type planHashPayload struct {
	DocHash       string              `json:"docHash"`
	MacroHash     string              `json:"macroHash"`
	DocRelPath    string              `json:"docRelPath"`
	MacroRelPath  string              `json:"macroRelPath"`
	FieldReads    []macro.FieldRead   `json:"fieldReads"`
	FieldChanges  []macro.FieldChange `json:"fieldChanges"`
	AttachReads   []macro.AttachRead  `json:"attachReads"`
	Writes        []macro.FileWrite   `json:"writes"`
	ResultDocHash string              `json:"resultDocHash"`
}

// ComputePlanHash 对完整效果计划计算 SHA-256。
func ComputePlanHash(p *PlanRecord) string {
	payload := planHashPayload{
		DocHash:       p.DocHash,
		MacroHash:     p.MacroHash,
		DocRelPath:    p.DocRelPath,
		MacroRelPath:  p.MacroRelPath,
		FieldReads:    p.FieldReads,
		FieldChanges:  p.FieldChanges,
		AttachReads:   p.AttachReads,
		Writes:        p.Writes,
		ResultDocHash: p.ResultDocHash,
	}
	b, _ := json.Marshal(payload)
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// ApprovalRecord 是一次批准的绑定凭证：源文档哈希 + 宏哈希 + 完整计划快照。
type ApprovalRecord struct {
	ID        string    `json:"id"`
	PlanID    string    `json:"planId"`
	Approver  string    `json:"approver"`
	CreatedAt time.Time `json:"createdAt"`

	DocHash   string `json:"docHash"`
	MacroHash string `json:"macroHash"`
	PlanHash  string `json:"planHash"`

	// Plan 是批准时冻结的完整计划快照（含全部文件内容）。
	Plan *PlanRecord `json:"plan"`

	Status string      `json:"status"` // approved | executed | failed
	Result *ExecResult `json:"result,omitempty"`
}

// ApprovalSummary 是批准列表用的摘要。
type ApprovalSummary struct {
	ID        string    `json:"id"`
	PlanID    string    `json:"planId"`
	Approver  string    `json:"approver"`
	CreatedAt time.Time `json:"createdAt"`
	DocHash   string    `json:"docHash"`
	MacroHash string    `json:"macroHash"`
	PlanHash  string    `json:"planHash"`
	Status    string    `json:"status"`
	OK        bool      `json:"ok"`
	Changes   int       `json:"fieldChanges"`
	Writes    int       `json:"fileWrites"`
}

// OpResult 是单个计划操作的执行结果。
type OpResult struct {
	Seq    int    `json:"seq"`
	Kind   string `json:"kind"` // field | file | document
	Target string `json:"target"`
	OK     bool   `json:"ok"`
	Detail string `json:"detail,omitempty"`
	SHA256 string `json:"sha256,omitempty"`
	Size   int    `json:"size,omitempty"`
}

// ExecResult 是整份计划的事务执行结果。
type ExecResult struct {
	OK             bool       `json:"ok"`
	Committed      bool       `json:"committed"`
	RolledBack     bool       `json:"rolledBack"`
	StartedAt      time.Time  `json:"startedAt"`
	FinishedAt     time.Time  `json:"finishedAt"`
	Results        []OpResult `json:"results"`
	DocumentSHA256 string     `json:"documentSha256"`
	Error          string     `json:"error,omitempty"`
}
