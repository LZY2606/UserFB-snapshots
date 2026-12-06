package wiz

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// Layout describes the only directory tree the installer is allowed to write
// to. Everything under Root is the operator-designated temporary sandbox.
//
//	Root/
//	  target/   the simulated desktop application install directory
//	  state/    journal, backups and per-run artifacts
//	    journal.jsonl
//	    backups/<runID>/...
type Layout struct {
	Root    string
	Target  string
	State   string
	Backups string
	Journal string
}

// NewLayout resolves root, validates it is not a well-known system location
// and creates the working tree. All later path resolution goes through
// SafeJoin so no operation can escape Root.
func NewLayout(root string) (*Layout, error) {
	if strings.TrimSpace(root) == "" {
		return nil, fmt.Errorf("必须通过 --root 指定允许操作的临时目录")
	}
	abs, err := filepath.Abs(root)
	if err != nil {
		return nil, err
	}
	if err := ValidateRoot(abs); err != nil {
		return nil, err
	}
	l := &Layout{
		Root:    abs,
		Target:  filepath.Join(abs, "target"),
		State:   filepath.Join(abs, "state"),
		Backups: filepath.Join(abs, "state", "backups"),
		Journal: filepath.Join(abs, "state", "journal.jsonl"),
	}
	for _, d := range []string{l.Root, l.Target, l.State, l.Backups} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			return nil, fmt.Errorf("创建工作目录 %s 失败: %w", d, err)
		}
	}
	return l, nil
}

// ValidateRoot refuses obviously system-owned locations. The primary safety
// boundary is SafeJoin confinement; this guard prevents a mistaken
// "--root /" from turning into writes at the filesystem root.
func ValidateRoot(abs string) error {
	resolved := abs
	if r, err := filepath.EvalSymlinks(abs); err == nil {
		resolved = r
	}
	home, _ := os.UserHomeDir()
	sysPrefixes := []string{
		"/", "/System", "/usr", "/bin", "/sbin", "/etc",
		"/Library", "/Applications", "/private/etc", "/private/System",
		"/private/var/db", "/private/var/root",
		"/Windows", "/Program Files", "/Program Files (x86)",
	}
	for _, p := range sysPrefixes {
		if resolved == p || strings.HasPrefix(resolved, p+string(os.PathSeparator)) {
			// /tmp and /private/tmp are legitimate temp areas even though
			// they sit under the /private prefix on macOS.
			if p == "/" && (resolved == "/tmp" || strings.HasPrefix(resolved, "/tmp/") ||
				resolved == "/private/tmp" || strings.HasPrefix(resolved, "/private/tmp/")) {
				continue
			}
			return fmt.Errorf("拒绝在系统目录 %s 下操作：请指定一个专用临时目录（例如 $TMPDIR/install-wizard-demo）", resolved)
		}
	}
	if home != "" && resolved == home {
		return fmt.Errorf("拒绝直接在用户主目录 %s 下操作：请指定专用临时目录", resolved)
	}
	return nil
}

// SafeJoin joins base with rel and guarantees the result stays inside base.
// Absolute paths and ".." escapes are rejected.
func SafeJoin(base, rel string) (string, error) {
	if rel == "" {
		return base, nil
	}
	if filepath.IsAbs(rel) {
		return "", fmt.Errorf("不允许绝对目标路径: %s", rel)
	}
	clean := filepath.Clean(rel)
	if clean == ".." || strings.HasPrefix(clean, ".."+string(os.PathSeparator)) {
		return "", fmt.Errorf("路径越界（包含 ..）: %s", rel)
	}
	p := filepath.Join(base, clean)
	relToBase, err := filepath.Rel(base, p)
	if err != nil {
		return "", err
	}
	if relToBase == ".." || strings.HasPrefix(relToBase, ".."+string(os.PathSeparator)) || filepath.IsAbs(relToBase) {
		return "", fmt.Errorf("路径越界: %s -> %s", rel, p)
	}
	return p, nil
}

// TargetJoin resolves a target-relative install path inside the target dir,
// and therefore inside Root.
func (l *Layout) TargetJoin(rel string) (string, error) {
	p, err := SafeJoin(l.Target, rel)
	if err != nil {
		return "", err
	}
	// Defence in depth: must remain under Root.
	if inside, err := filepath.Rel(l.Root, p); err != nil || inside == ".." || strings.HasPrefix(inside, ".."+string(os.PathSeparator)) {
		return "", fmt.Errorf("目标路径超出指定根目录: %s", rel)
	}
	return p, nil
}

// StateJoin resolves a state-relative artifact path (backup files etc.).
func (l *Layout) StateJoin(rel string) (string, error) {
	return SafeJoin(l.State, rel)
}

// BackupRunDir returns (and creates) the backup directory for a run.
func (l *Layout) BackupRunDir(runID string) (string, error) {
	d, err := SafeJoin(l.Backups, sanitizeToken(runID))
	if err != nil {
		return "", err
	}
	if err := os.MkdirAll(d, 0o700); err != nil {
		return "", err
	}
	return d, nil
}

// sanitizeToken turns an step/run id into a safe filename component.
func sanitizeToken(s string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		return "x"
	}
	var b strings.Builder
	for _, r := range s {
		switch {
		case r >= 'a' && r <= 'z', r >= 'A' && r <= 'Z', r >= '0' && r <= '9', r == '-', r == '_', r == '.':
			b.WriteRune(r)
		default:
			b.WriteByte('_')
		}
	}
	out := b.String()
	if len(out) > 120 {
		out = out[:120]
	}
	return out
}

// RelToState returns path relative to the state dir for journal/API display.
func (l *Layout) RelToState(abs string) string {
	rel, err := filepath.Rel(l.State, abs)
	if err != nil {
		return abs
	}
	return filepath.ToSlash(rel)
}
