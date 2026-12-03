// Package wb 实现文档宏安全工作台的服务端：工作区种子、清单权限、
// 预览计划存储、批准绑定、事务化执行与 HTTP API。仅使用 Go 标准库。
package wb

import (
	"crypto/rand"
	"crypto/sha256"
	"embed"
	"encoding/hex"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

//go:embed seed/document.json seed/manifest.json seed/macros/*.macro seed/attachments/* seed/out/.gitkeep
var seedFS embed.FS

// 工作区内的固定相对路径。
const (
	DefaultDocumentRel = "document.json"
	ManifestRel        = "manifest.json"
	MacrosDirRel       = "macros"
	AttachmentsDirRel  = "attachments"
	OutDirRel          = "out"
	PlansDir           = "plans"
	ApprovalsDir       = "approvals"
	TxDir              = "tx"
)

// SeedFiles 是需要从嵌入种子复制到工作区的文件（embed 路径 -> 相对工作区路径）。
var seedFiles = map[string]string{
	"seed/document.json":                         DefaultDocumentRel,
	"seed/manifest.json":                         ManifestRel,
	"seed/out/.gitkeep":                          filepath.Join(OutDirRel, ".gitkeep"),
	"seed/macros/welcome.macro":                  filepath.Join(MacrosDirRel, "welcome.macro"),
	"seed/macros/quarterly_report.macro":         filepath.Join(MacrosDirRel, "quarterly_report.macro"),
	"seed/macros/evil_traversal.macro":           filepath.Join(MacrosDirRel, "evil_traversal.macro"),
	"seed/macros/evil_unauthorized_attach.macro": filepath.Join(MacrosDirRel, "evil_unauthorized_attach.macro"),
	"seed/macros/evil_overwrite_doc.macro":       filepath.Join(MacrosDirRel, "evil_overwrite_doc.macro"),
	"seed/macros/evil_bait_hidden.macro":         filepath.Join(MacrosDirRel, "evil_bait_hidden.macro"),
	"seed/attachments/customers.csv":             filepath.Join(AttachmentsDirRel, "customers.csv"),
	"seed/attachments/product_manifest.txt":      filepath.Join(AttachmentsDirRel, "product_manifest.txt"),
}

// EnsureDirs 创建工作区与状态目录结构。
func EnsureDirs(ws, state string) error {
	dirs := []string{
		ws,
		filepath.Join(ws, MacrosDirRel),
		filepath.Join(ws, AttachmentsDirRel),
		filepath.Join(ws, OutDirRel),
		state,
		filepath.Join(state, PlansDir),
		filepath.Join(state, ApprovalsDir),
		filepath.Join(state, TxDir),
	}
	for _, d := range dirs {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return err
		}
	}
	return nil
}

// InitWorkspace 把嵌入的演示种子写入工作区。force=false 时不覆盖已存在文件
// （正常启动保留用户编辑）；force=true 用于“重置演示环境”。
func InitWorkspace(ws, state string, force bool) error {
	if err := EnsureDirs(ws, state); err != nil {
		return err
	}
	for embedPath, rel := range seedFiles {
		dst := filepath.Join(ws, rel)
		if !force {
			if _, err := os.Lstat(dst); err == nil {
				continue
			}
		}
		data, err := seedFS.ReadFile(embedPath)
		if err != nil {
			return err
		}
		if err := AtomicWriteFile(dst, data, 0o644); err != nil {
			return err
		}
	}
	CleanupLeftoverTemps(ws)
	return nil
}

// ResetWorkspace 删除并重建工作区与状态目录，恢复初始演示环境。
func ResetWorkspace(ws, state string) error {
	if err := os.RemoveAll(ws); err != nil {
		return err
	}
	if err := os.RemoveAll(state); err != nil {
		return err
	}
	return InitWorkspace(ws, state, true)
}

// CleanupLeftoverTemps 清理上次进程异常退出可能留下的临时文件。
func CleanupLeftoverTemps(ws string) {
	_ = filepath.WalkDir(ws, func(p string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return nil
		}
		name := d.Name()
		if strings.Contains(name, ".tmp-wb-") || strings.Contains(name, ".bak-wb-") {
			_ = os.Remove(p)
		}
		return nil
	})
}

// AtomicWriteFile 在目标同目录写临时文件并原子改名，保证读者只会看到
// 完整的旧内容或完整的新内容。
func AtomicWriteFile(path string, data []byte, perm os.FileMode) error {
	dir := filepath.Dir(path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	suffix, err := randHex(8)
	if err != nil {
		return err
	}
	tmp := filepath.Join(dir, "."+filepath.Base(path)+".tmp-wb-"+suffix)
	if err := os.WriteFile(tmp, data, perm); err != nil {
		return err
	}
	if err := os.Rename(tmp, path); err != nil {
		_ = os.Remove(tmp)
		return err
	}
	return nil
}

// RandID 生成带前缀的不可猜测 ID。
func RandID(prefix string) (string, error) {
	h, err := randHex(6)
	if err != nil {
		return "", err
	}
	return prefix + "-" + h, nil
}

func randHex(n int) (string, error) {
	b := make([]byte, n)
	if _, err := rand.Read(b); err != nil {
		return "", err
	}
	return hex.EncodeToString(b), nil
}

// SHA256Hex 返回字节的 SHA-256 十六进制。
func SHA256Hex(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

// SlugID 把用户提供的宏名转换为安全的文件 ID（小写字母数字、-、_）。
func SlugID(name string) string {
	var b strings.Builder
	for _, r := range strings.ToLower(strings.TrimSpace(name)) {
		switch {
		case r >= 'a' && r <= 'z', r >= '0' && r <= '9', r == '_':
			b.WriteRune(r)
		case r == '-' || r == ' ':
			b.WriteByte('-')
		}
	}
	id := strings.Trim(b.String(), "-")
	if id == "" {
		id = "macro"
	}
	if len(id) > 48 {
		id = id[:48]
	}
	return id
}

// ValidMacroID 校验宏 ID 只含安全字符，杜绝路径穿越。
func ValidMacroID(id string) bool {
	if id == "" || len(id) > 64 {
		return false
	}
	for i, r := range id {
		switch {
		case r >= 'a' && r <= 'z', r >= '0' && r <= '9', r == '_', r == '-':
		default:
			return false
		}
		if i == 0 && r == '-' {
			return false
		}
	}
	return true
}
