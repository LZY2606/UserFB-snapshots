package wiz

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
)

// ManifestEntry is one record of the package manifest (materials/manifest.json).
type ManifestEntry struct {
	Path   string `json:"path"`
	SHA256 string `json:"sha256"`
}

// PackageDTO is the API/CLI view of the verified package.
type PackageDTO struct {
	ManifestPath string          `json:"manifestPath"`
	PackageDir   string          `json:"packageDir"`
	Entries      []VerifiedEntry `json:"entries"`
	AllVerified  bool            `json:"allVerified"`
}

// VerifiedEntry is a manifest entry plus its resolved source and check result.
type VerifiedEntry struct {
	ManifestEntry
	SourcePath string `json:"sourcePath"`
	InstallRel string `json:"installRel"` // target-relative destination
	Size       int64  `json:"size"`
	ActualSHA  string `json:"actualSha256"`
	OK         bool   `json:"ok"`
	Error      string `json:"error,omitempty"`
}

// LoadPackage loads and verifies the offline package described by a manifest.
// manifestArg may be the manifest file or the directory containing it.
// Entry paths in the supplied materials are repository-root relative
// ("materials/cases.json"), so resolution walks ancestor directories.
func LoadPackage(manifestArg string) (*PackageDTO, error) {
	if manifestArg == "" {
		manifestArg = "materials"
	}
	st, err := os.Stat(manifestArg)
	if err != nil {
		return nil, fmt.Errorf("找不到安装包清单 %s: %w", manifestArg, err)
	}
	manifestPath := manifestArg
	if st.IsDir() {
		manifestPath = filepath.Join(manifestArg, "manifest.json")
	}
	raw, err := os.ReadFile(manifestPath)
	if err != nil {
		return nil, fmt.Errorf("读取清单失败 %s: %w", manifestPath, err)
	}
	var entries []ManifestEntry
	if err := json.Unmarshal(raw, &entries); err != nil {
		return nil, fmt.Errorf("清单不是合法 JSON 数组: %w", err)
	}
	manifestDir, _ := filepath.Abs(filepath.Dir(manifestPath))
	cwd, _ := os.Getwd()

	pkg := &PackageDTO{ManifestPath: manifestPath, PackageDir: manifestDir}
	allOK := true
	for _, e := range entries {
		ve := VerifiedEntry{ManifestEntry: e}
		src := resolveEntrySource(manifestDir, cwd, e.Path)
		ve.SourcePath = src
		if src == "" {
			ve.Error = "清单中的文件无法定位: " + e.Path
			allOK = false
			pkg.Entries = append(pkg.Entries, ve)
			continue
		}
		data, err := os.ReadFile(src)
		if err != nil {
			ve.Error = err.Error()
			allOK = false
			pkg.Entries = append(pkg.Entries, ve)
			continue
		}
		sum := sha256.Sum256(data)
		ve.ActualSHA = hex.EncodeToString(sum[:])
		ve.Size = int64(len(data))
		ve.OK = stringsEqualFold(ve.ActualSHA, e.SHA256)
		if !ve.OK {
			ve.Error = "sha256 校验失败（材料可能被改动）"
			allOK = false
		}
		ve.InstallRel = InstallRelFromEntry(e.Path, filepath.Base(manifestDir))
		pkg.Entries = append(pkg.Entries, ve)
	}
	pkg.AllVerified = allOK
	return pkg, nil
}

// resolveEntrySource tries the path as given (relative to cwd), next to the
// manifest, and under any ancestor of the manifest directory.
func resolveEntrySource(manifestDir, cwd, entryPath string) string {
	candidates := []string{}
	if filepath.IsAbs(entryPath) {
		candidates = append(candidates, entryPath)
	} else {
		if cwd != "" {
			candidates = append(candidates, filepath.Join(cwd, entryPath))
		}
		candidates = append(candidates, filepath.Join(manifestDir, entryPath))
		candidates = append(candidates, filepath.Join(manifestDir, filepath.Base(entryPath)))
		dir := manifestDir
		for i := 0; i < 8; i++ {
			parent := filepath.Dir(dir)
			if parent == dir {
				break
			}
			candidates = append(candidates, filepath.Join(parent, entryPath))
			dir = parent
		}
	}
	for _, c := range candidates {
		if info, err := os.Stat(c); err == nil && !info.IsDir() {
			abs, _ := filepath.Abs(c)
			return abs
		}
	}
	return ""
}

// InstallRelFromEntry maps a manifest path to the target-relative install
// path, stripping the package directory name as its first segment
// ("materials/cases.json" -> "cases.json").
func InstallRelFromEntry(entryPath, packageDirBase string) string {
	p := filepath.ToSlash(filepath.Clean(entryPath))
	parts := splitSlash(p)
	if len(parts) > 1 && packageDirBase != "" && parts[0] == packageDirBase {
		parts = parts[1:]
	}
	return filepath.Join(parts...)
}

func splitSlash(p string) []string {
	var out []string
	cur := ""
	for _, r := range p {
		if r == '/' {
			if cur != "" {
				out = append(out, cur)
			}
			cur = ""
		} else {
			cur += string(r)
		}
	}
	if cur != "" {
		out = append(out, cur)
	}
	return out
}

func stringsEqualFold(a, b string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := 0; i < len(a); i++ {
		ca, cb := a[i], b[i]
		if ca >= 'A' && ca <= 'Z' {
			ca += 'a' - 'A'
		}
		if cb >= 'A' && cb <= 'Z' {
			cb += 'a' - 'A'
		}
		if ca != cb {
			return false
		}
	}
	return true
}
