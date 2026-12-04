// Package workbench 实现宏安全工作台的服务端：
// 工作区存储与原子发布、预览计划、哈希绑定的批准记录、
// 事务化执行器（失败回滚）、审计日志、HTTP API 与攻击自检场景。
// 仅使用 Go 标准库。
package workbench

import (
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"time"
)

// 状态常量。
const (
	StatusApproved    = "approved"
	StatusApplied     = "applied"
	StatusApplyFailed = "apply_failed"
)

// Document 是被编辑的源文档；字段保持顺序以便界面逐项展示。
type Document struct {
	ID     string  `json:"id"`
	Name   string  `json:"name"`
	Fields []Field `json:"fields"`
}

// Field 是文档字段。
type Field struct {
	Key   string `json:"key"`
	Value string `json:"value"`
}

// FieldMap 返回 key -> value 快照。
func (d *Document) FieldMap() map[string]string {
	m := make(map[string]string, len(d.Fields))
	for _, f := range d.Fields {
		m[f.Key] = f.Value
	}
	return m
}

// Manifest 是“文档清单”：列出宏被允许读写的字段与可引用的附件及授予状态。
type Manifest struct {
	Version     int               `json:"version"`
	Document    string            `json:"document"`
	Fields      []string          `json:"fields"`
	Attachments []AttachmentGrant `json:"attachments"`
}

// AttachmentGrant 是一条附件授权记录。
type AttachmentGrant struct {
	ID      string `json:"id"`
	Path    string `json:"path"`
	Granted bool   `json:"granted"`
	Note    string `json:"note,omitempty"`
}

// FieldChange 是聚合后的字段修改（旧值 -> 新值）。
type FieldChange struct {
	Key     string `json:"key"`
	Old     string `json:"old"`
	New     string `json:"new"`
	Changed bool   `json:"changed"`
}

// FieldStep 是单条 set 指令的有序记录。
type FieldStep struct {
	Line  int    `json:"line"`
	Key   string `json:"key"`
	Value string `json:"value"`
}

// PlannedFile 是计划中的一个文件输出；Content 是执行时要写入的确切字节。
type PlannedFile struct {
	Index         int    `json:"index"`
	Line          int    `json:"line"`
	RequestedPath string `json:"requestedPath"`
	Path          string `json:"path"` // 归一化后的工作区相对路径（斜杠）
	Content       string `json:"content"`
	Bytes         int    `json:"bytes"`
	AfterSHA256   string `json:"afterSha256"`
	Existed       bool   `json:"existed"`
	BeforeSHA256  string `json:"beforeSha256,omitempty"`
}

// AttachmentUse 是计划中记录的附件引用证据。
type AttachmentUse struct {
	ID     string `json:"id"`
	Ref    string `json:"ref"`
	SHA256 string `json:"sha256"`
	Bytes  int    `json:"bytes"`
}

// Plan 是完整效果计划，也是批准绑定与执行的唯一依据。
// 其中所有值都是具体的；执行阶段不会再次解析宏。
type Plan struct {
	Version         int             `json:"version"`
	DocPath         string          `json:"docPath"`
	DocBeforeSHA256 string          `json:"docBeforeSha256"`
	DocAfterContent string          `json:"docAfterContent"`
	DocAfterSHA256  string          `json:"docAfterSha256"`
	FieldSteps      []FieldStep     `json:"fieldSteps"`
	FieldChanges    []FieldChange   `json:"fieldChanges"`
	FileWrites      []PlannedFile   `json:"fileWrites"`
	Attachments     []AttachmentUse `json:"attachments"`
	DirectiveCount  int             `json:"directiveCount"`
}

// Violation 是计划阶段的一条安全/策略拒绝原因。
type Violation struct {
	Code    string `json:"code"`
	Line    int    `json:"line,omitempty"`
	Path    string `json:"path,omitempty"`
	Message string `json:"message"`
}

// ApprovalRecord 是批准记录：绑定源文档哈希、宏哈希与计划哈希，
// 并内嵌完整计划；执行时只运行内嵌计划。
type ApprovalRecord struct {
	ID         string       `json:"id"`
	CreatedAt  time.Time    `json:"createdAt"`
	Status     string       `json:"status"`
	MacroRef   string       `json:"macroRef,omitempty"`
	FileBacked bool         `json:"fileBacked"`
	DocHash    string       `json:"docHash"`
	MacroHash  string       `json:"macroHash"`
	PlanHash   string       `json:"planHash"`
	PreviewID  string       `json:"previewId"`
	Plan       *Plan        `json:"plan"`
	AppliedAt  *time.Time   `json:"appliedAt,omitempty"`
	Report     *ApplyReport `json:"report,omitempty"`
	LastError  string       `json:"lastError,omitempty"`
}

// HashBytes 返回字节的 SHA-256 十六进制。
func HashBytes(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

// HashString 返回字符串 UTF-8 字节的 SHA-256。
func HashString(s string) string { return HashBytes([]byte(s)) }

// CanonicalJSON 以固定结构序列化计划（无 map，字段顺序确定），用于计划哈希。
func CanonicalJSON(v any) ([]byte, error) {
	return json.Marshal(v)
}

// PlanHash 计算完整效果计划的哈希。
func PlanHash(p *Plan) string {
	b, err := CanonicalJSON(p)
	if err != nil {
		// 计划只含可序列化的具体类型，不可能失败。
		panic(err)
	}
	return HashBytes(b)
}

// NewID 生成带前缀的随机标识。
func NewID(prefix string) string {
	var b [8]byte
	if _, err := rand.Read(b[:]); err != nil {
		// crypto/rand 不可用时不应发生；退化为时间戳也比空 ID 强。
		return prefix + time.Now().Format("20060102T150405")
	}
	return prefix + hex.EncodeToString(b[:])
}

// MarshalDoc 以与种子文件一致的缩进格式序列化文档并追加换行。
func MarshalDoc(d *Document) ([]byte, error) {
	b, err := json.MarshalIndent(d, "", "  ")
	if err != nil {
		return nil, err
	}
	return append(b, '\n'), nil
}

// MarshalManifest 序列化清单。
func MarshalManifest(m *Manifest) ([]byte, error) {
	b, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		return nil, err
	}
	return append(b, '\n'), nil
}
