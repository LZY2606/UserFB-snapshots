package workbench

import (
	"bufio"
	"encoding/json"
	"io"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"
)

// Store 封装工作区文件布局与原子发布。
type Store struct {
	Root         string
	DocRel       string
	ManifestRel  string
	WorkbenchRel string
}

// NewStore 打开（不创建）工作区存储。
func NewStore(root string) (*Store, error) {
	abs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	return &Store{
		Root:         abs,
		DocRel:       "doc.json",
		ManifestRel:  "manifest.json",
		WorkbenchRel: ".workbench",
	}, nil
}

func (s *Store) DocPath() string        { return filepath.Join(s.Root, s.DocRel) }
func (s *Store) ManifestPath() string   { return filepath.Join(s.Root, s.ManifestRel) }
func (s *Store) WBPath() string         { return filepath.Join(s.Root, s.WorkbenchRel) }
func (s *Store) ApprovalsDir() string   { return filepath.Join(s.WBPath(), "approvals") }
func (s *Store) BackupsDir() string     { return filepath.Join(s.WBPath(), "backups") }
func (s *Store) TxDir() string          { return filepath.Join(s.WBPath(), "tx") }
func (s *Store) AuditPath() string      { return filepath.Join(s.WBPath(), "audit.jsonl") }
func (s *Store) MacrosDir() string      { return filepath.Join(s.Root, "macros") }
func (s *Store) AttachmentsDir() string { return filepath.Join(s.Root, "attachments") }
func (s *Store) OutputsDir() string     { return filepath.Join(s.Root, "outputs") }

// EnsureDirs 创建运行所需目录。
func (s *Store) EnsureDirs() error {
	for _, d := range []string{s.Root, s.ApprovalsDir(), s.BackupsDir(), s.TxDir(), s.MacrosDir(), s.AttachmentsDir(), s.OutputsDir()} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return err
		}
	}
	return nil
}

// AtomicWriteFile 在目标同目录写临时文件、fsync 后原子改名，
// 保证读者要么看到旧内容、要么看到完整新内容。
func AtomicWriteFile(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, "."+filepath.Base(path)+".tmp-*")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()
	if err := tmp.Chmod(perm); err != nil {
		_ = tmp.Close()
		return err
	}
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, path); err != nil {
		return err
	}
	cleanup = false
	syncDirBestEffort(dir)
	return nil
}

func syncDirBestEffort(dir string) {
	if d, err := os.Open(dir); err == nil {
		_ = d.Sync()
		_ = d.Close()
	}
}

// CopyFile 复制文件内容（用于执行前备份）。
func CopyFile(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
		return err
	}
	out, err := os.OpenFile(dst, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		_ = out.Close()
		return err
	}
	if err := out.Sync(); err != nil {
		_ = out.Close()
		return err
	}
	return out.Close()
}

// LoadDoc 读取源文档，返回文档、原始字节与字节哈希。
func (s *Store) LoadDoc() (*Document, []byte, string, error) {
	b, err := os.ReadFile(s.DocPath())
	if err != nil {
		return nil, nil, "", err
	}
	var d Document
	if err := json.Unmarshal(b, &d); err != nil {
		return nil, b, HashBytes(b), err
	}
	return &d, b, HashBytes(b), nil
}

// SaveDoc 原子发布文档。
func (s *Store) SaveDoc(d *Document) (string, error) {
	b, err := MarshalDoc(d)
	if err != nil {
		return "", err
	}
	if err := AtomicWriteFile(s.DocPath(), b, 0o644); err != nil {
		return "", err
	}
	return HashBytes(b), nil
}

// LoadManifest 读取文档清单。
func (s *Store) LoadManifest() (*Manifest, error) {
	b, err := os.ReadFile(s.ManifestPath())
	if err != nil {
		return nil, err
	}
	var m Manifest
	if err := json.Unmarshal(b, &m); err != nil {
		return nil, err
	}
	if m.Version == 0 {
		m.Version = 1
	}
	return &m, nil
}

// SaveManifest 原子保存清单（授权开关）。
func (s *Store) SaveManifest(m *Manifest) error {
	b, err := MarshalManifest(m)
	if err != nil {
		return err
	}
	return AtomicWriteFile(s.ManifestPath(), b, 0o644)
}

// SaveApproval 持久化批准记录。
func (s *Store) SaveApproval(rec *ApprovalRecord) error {
	b, err := json.MarshalIndent(rec, "", "  ")
	if err != nil {
		return err
	}
	return AtomicWriteFile(filepath.Join(s.ApprovalsDir(), rec.ID+".json"), append(b, '\n'), 0o644)
}

// LoadApproval 按 ID 读取批准记录。
func (s *Store) LoadApproval(id string) (*ApprovalRecord, error) {
	if !strings.HasPrefix(id, "ap_") || strings.ContainsAny(id, `/\`) {
		return nil, os.ErrNotExist
	}
	b, err := os.ReadFile(filepath.Join(s.ApprovalsDir(), id+".json"))
	if err != nil {
		return nil, err
	}
	var rec ApprovalRecord
	if err := json.Unmarshal(b, &rec); err != nil {
		return nil, err
	}
	return &rec, nil
}

// ApprovalSummary 是批准记录的列表摘要。
type ApprovalSummary struct {
	ID        string     `json:"id"`
	Status    string     `json:"status"`
	CreatedAt time.Time  `json:"createdAt"`
	AppliedAt *time.Time `json:"appliedAt,omitempty"`
	DocHash   string     `json:"docHash"`
	MacroHash string     `json:"macroHash"`
	PlanHash  string     `json:"planHash"`
	Error     string     `json:"lastError,omitempty"`
}

// ListApprovals 返回最近的批准记录摘要（新的在前）。
func (s *Store) ListApprovals(limit int) []ApprovalSummary {
	entries, err := os.ReadDir(s.ApprovalsDir())
	if err != nil {
		return nil
	}
	var out []ApprovalSummary
	for _, e := range entries {
		if e.IsDir() || !strings.HasSuffix(e.Name(), ".json") {
			continue
		}
		b, err := os.ReadFile(filepath.Join(s.ApprovalsDir(), e.Name()))
		if err != nil {
			continue
		}
		var rec ApprovalRecord
		if json.Unmarshal(b, &rec) != nil {
			continue
		}
		out = append(out, ApprovalSummary{
			ID: rec.ID, Status: rec.Status, CreatedAt: rec.CreatedAt, AppliedAt: rec.AppliedAt,
			DocHash: rec.DocHash, MacroHash: rec.MacroHash, PlanHash: rec.PlanHash, Error: rec.LastError,
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].CreatedAt.After(out[j].CreatedAt) })
	if limit > 0 && len(out) > limit {
		out = out[:limit]
	}
	return out
}

// AuditEntry 是一条审计日志。
type AuditEntry struct {
	Time       time.Time      `json:"ts"`
	Event      string         `json:"event"`
	ApprovalID string         `json:"approvalId,omitempty"`
	PreviewID  string         `json:"previewId,omitempty"`
	Detail     string         `json:"detail,omitempty"`
	Fields     map[string]any `json:"fields,omitempty"`
}

// AuditLog 是追加式 JSONL 审计日志。
type AuditLog struct {
	path string
	mu   sync.Mutex
}

// NewAuditLog 创建审计日志。
func NewAuditLog(path string) *AuditLog { return &AuditLog{path: path} }

// Append 追加一条审计记录。
func (l *AuditLog) Append(entry AuditEntry) {
	if entry.Time.IsZero() {
		entry.Time = time.Now().UTC()
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	if err := os.MkdirAll(filepath.Dir(l.path), 0o755); err != nil {
		return
	}
	b, err := json.Marshal(entry)
	if err != nil {
		return
	}
	f, err := os.OpenFile(l.path, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
	if err != nil {
		return
	}
	defer f.Close()
	_, _ = f.Write(append(b, '\n'))
}

// Tail 读取最近 n 条审计记录（旧的在前）。
func (l *AuditLog) Tail(n int) []AuditEntry {
	f, err := os.Open(l.path)
	if err != nil {
		return nil
	}
	defer f.Close()
	var all []AuditEntry
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 1024*1024), 4*1024*1024)
	for sc.Scan() {
		line := sc.Bytes()
		if len(strings.TrimSpace(string(line))) == 0 {
			continue
		}
		var e AuditEntry
		if json.Unmarshal(line, &e) == nil {
			all = append(all, e)
		}
	}
	if n > 0 && len(all) > n {
		all = all[len(all)-n:]
	}
	return all
}
