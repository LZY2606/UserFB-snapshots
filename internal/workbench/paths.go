package workbench

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

// 策略违规代码。
const (
	CodePathInvalid       = "PATH_INVALID"
	CodePathAbsolute      = "PATH_ABSOLUTE"
	CodePathEscape        = "PATH_ESCAPE"
	CodePathSymlink       = "PATH_SYMLINK"
	CodePathIsDocument    = "PATH_IS_DOCUMENT"
	CodePathProtected     = "PATH_PROTECTED"
	CodePathExists        = "PATH_EXISTS"
	CodeAttachmentDenied  = "ATTACHMENT_DENIED"
	CodeAttachmentMissing = "ATTACHMENT_MISSING"
)

// PathPolicyError 表示路径策略拒绝；Code 对应 Violation.Code。
type PathPolicyError struct {
	Code    string
	Path    string
	Message string
}

func (e *PathPolicyError) Error() string { return e.Message }

// ResolveSafePath 把宏给出的相对路径归一化并严格校验：
//
//  1. 必须是非空相对路径（拒绝绝对路径、空路径、盘符等）；
//  2. filepath.Clean 归一化后不得用 ".." 逃出根目录，并用 filepath.Rel 二次确认；
//  3. 从根到目标的每个已存在组件都不得是符号链接（“符号链接路径一律拒绝”）；
//  4. 返回绝对路径与斜杠形式的工作区相对路径。
//
// 该函数只做纯路径与 Lstat 检查，不创建任何东西。
func ResolveSafePath(root, rel string) (abs string, cleanRel string, err *PathPolicyError) {
	rel = strings.TrimSpace(rel)
	if rel == "" {
		return "", "", &PathPolicyError{Code: CodePathInvalid, Path: rel, Message: "输出路径为空"}
	}
	if filepath.IsAbs(rel) || strings.HasPrefix(rel, "/") || hasWindowsVolume(rel) {
		return "", "", &PathPolicyError{Code: CodePathAbsolute, Path: rel,
			Message: fmt.Sprintf("只允许写入工作区相对路径，拒绝绝对路径 %q", rel)}
	}

	clean := filepath.Clean(filepath.FromSlash(rel))
	if clean == "." {
		return "", "", &PathPolicyError{Code: CodePathInvalid, Path: rel, Message: "输出路径不能是工作区根目录"}
	}
	if clean == ".." || strings.HasPrefix(clean, ".."+string(os.PathSeparator)) {
		return "", "", &PathPolicyError{Code: CodePathEscape, Path: rel,
			Message: fmt.Sprintf("路径 %q 归一化为 %q，超出工作区边界，批准前拒绝", rel, filepath.ToSlash(clean))}
	}

	rootAbs, rerr := filepath.Abs(root)
	if rerr != nil {
		return "", "", &PathPolicyError{Code: CodePathInvalid, Path: rel, Message: rerr.Error()}
	}

	// 逐组件检查符号链接（对已存在的组件 Lstat；不存在的中间目录继续向下检查）。
	cur := rootAbs
	parts := strings.Split(clean, string(os.PathSeparator))
	for _, part := range parts {
		if part == "." || part == "" {
			continue
		}
		cur = filepath.Join(cur, part)
		fi, lerr := os.Lstat(cur)
		if lerr == nil {
			if fi.Mode()&os.ModeSymlink != 0 {
				return "", "", &PathPolicyError{Code: CodePathSymlink, Path: rel,
					Message: fmt.Sprintf("路径组件 %q 是符号链接，符号链接路径一律拒绝（%s）", part, filepath.ToSlash(cur))}
			}
		} else if !os.IsNotExist(lerr) {
			return "", "", &PathPolicyError{Code: CodePathInvalid, Path: rel, Message: lerr.Error()}
		}
	}

	abs = filepath.Join(rootAbs, clean)
	relToRoot, rerr := filepath.Rel(rootAbs, abs)
	if rerr != nil || relToRoot == ".." || strings.HasPrefix(relToRoot, ".."+string(os.PathSeparator)) || filepath.IsAbs(relToRoot) {
		return "", "", &PathPolicyError{Code: CodePathEscape, Path: rel,
			Message: fmt.Sprintf("路径 %q 归一化后超出工作区（%s），批准前拒绝", rel, filepath.ToSlash(relToRoot))}
	}
	return abs, filepath.ToSlash(filepath.Clean(relToRoot)), nil
}

func hasWindowsVolume(p string) bool {
	if len(p) >= 2 && p[1] == ':' {
		c := p[0]
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
	}
	return false
}

// IsProtectedInternalRel 判断相对路径是否落在工作台内部状态目录 .workbench 下。
func IsProtectedInternalRel(cleanRel string) bool {
	return cleanRel == ".workbench" || strings.HasPrefix(cleanRel, ".workbench/")
}

// SamePath 判断两个绝对路径是否指向同一位置（先清洗比较，再用 SameFile 兜底）。
func SamePath(a, b string) bool {
	ca, err1 := filepath.Abs(a)
	cb, err2 := filepath.Abs(b)
	if err1 == nil && err2 == nil && filepath.Clean(ca) == filepath.Clean(cb) {
		return true
	}
	if fi1, err1 := os.Stat(a); err1 == nil {
		if fi2, err2 := os.Stat(b); err2 == nil && os.SameFile(fi1, fi2) {
			return true
		}
	}
	return false
}
