package macro

import (
	"os"
	"path/filepath"
	"strings"
)

// CheckWriteTarget 对 write 指令的具体路径做批准前策略校验（行号记为 0）。
func CheckWriteTarget(root, docRel, rel string) (cleanRel, abs string, issue *Issue) {
	return CheckWriteTargetAt(root, docRel, rel, 0)
}

// CheckWriteTargetAt 与 CheckWriteTarget 相同，但允许指定宏行号。
func CheckWriteTargetAt(root, docRel, rel string, line int) (string, string, *Issue) {
	if strings.TrimSpace(rel) == "" {
		return "", "", &Issue{Line: line, Code: CodePathEmpty, Message: "write 路径为空"}
	}
	if filepath.IsAbs(rel) {
		return "", "", &Issue{Line: line, Code: CodePathAbsolute, Path: rel, Message: "write 路径必须是工作区相对路径，拒绝绝对路径：" + rel}
	}
	if vol := filepath.VolumeName(rel); vol != "" {
		return "", "", &Issue{Line: line, Code: CodePathAbsolute, Path: rel, Message: "write 路径不允许带卷名/绝对盘符：" + rel}
	}

	cleanOS := filepath.Clean(filepath.FromSlash(rel))
	cleanSlash := filepath.ToSlash(cleanOS)
	if cleanOS == ".." || strings.HasPrefix(cleanOS, ".."+string(filepath.Separator)) {
		return "", "", &Issue{Line: line, Code: CodePathEscape, Path: cleanSlash,
			Message: "路径归一化后超出工作区（包含 .. 逃逸）：" + rel + " -> " + cleanSlash}
	}

	rootAbs, err := filepath.Abs(root)
	if err != nil {
		return "", "", &Issue{Line: line, Code: CodePathInvalid, Path: rel, Message: "工作区根路径无法解析：" + err.Error()}
	}
	rootReal := resolveExisting(rootAbs)

	// 规则 3：相对路径上的每个已存在组件都不能是符号链接。
	cur := rootAbs
	for _, comp := range strings.Split(cleanOS, string(filepath.Separator)) {
		if comp == "." || comp == "" {
			continue
		}
		cur = filepath.Join(cur, comp)
		fi, err := os.Lstat(cur)
		switch {
		case err == nil:
			if fi.Mode()&os.ModeSymlink != 0 {
				return "", "", &Issue{Line: line, Code: CodeSymlinkForbidden, Path: cleanSlash,
					Message: "符号链接路径一律拒绝：检测到符号链接组件 " + filepath.ToSlash(cur)}
			}
		case os.IsNotExist(err):
			// 尚不存在的组件不可能是符号链接，继续向下检查。
		default:
			return "", "", &Issue{Line: line, Code: CodePathInvalid, Path: rel, Message: "路径组件无法访问：" + err.Error()}
		}
	}

	joined := filepath.Join(rootAbs, cleanOS)
	targetReal := resolveExisting(joined)
	if !withinRoot(rootReal, targetReal) {
		return "", "", &Issue{Line: line, Code: CodePathEscape, Path: cleanSlash,
			Message: "路径解析后超出工作区：" + rel}
	}

	// 规则 5：保护源文档。
	docClean := filepath.Clean(filepath.FromSlash(docRel))
	docSlash := filepath.ToSlash(docClean)
	docAbs := filepath.Join(rootAbs, docClean)
	docReal := resolveExisting(docAbs)
	if samePath(targetReal, docReal) || samePath(joined, docAbs) || cleanSlash == docSlash {
		return "", "", &Issue{Line: line, Code: CodeOutputOverwritesDoc, Path: cleanSlash,
			Message: "输出路径指向源文档 " + docSlash + "，禁止在宏输出中覆盖源文档（文档只能通过批准后的原子发布更新）"}
	}
	// 同一文件（例如硬链接/已有 inode）也算覆盖源文档。
	if fi, err := os.Lstat(joined); err == nil {
		if di, derr := os.Stat(docAbs); derr == nil && os.SameFile(fi, di) {
			return "", "", &Issue{Line: line, Code: CodeOutputOverwritesDoc, Path: cleanSlash,
				Message: "输出路径与源文档是同一文件，禁止覆盖源文档"}
		}
	}

	// 规则 6：输出仅限新文件。
	if fi, err := os.Lstat(joined); err == nil {
		kind := "文件"
		if fi.IsDir() {
			kind = "目录"
		}
		return "", "", &Issue{Line: line, Code: CodePathTargetExists, Path: cleanSlash,
			Message: "输出仅限新文件，但目标" + kind + "已存在：" + cleanSlash + "（请换一个输出路径或先重置演示环境）"}
	} else if !os.IsNotExist(err) {
		return "", "", &Issue{Line: line, Code: CodePathInvalid, Path: rel, Message: "目标路径状态无法读取：" + err.Error()}
	}

	return cleanSlash, joined, nil
}

// resolveExisting 解析路径中所有已存在前缀的符号链接，不存在的尾部原样保留。
func resolveExisting(p string) string {
	cur := p
	var rest []string
	for {
		if _, err := os.Lstat(cur); err == nil {
			if real, err := filepath.EvalSymlinks(cur); err == nil {
				cur = real
			}
			break
		}
		parent := filepath.Dir(cur)
		if parent == cur {
			break
		}
		rest = append([]string{filepath.Base(cur)}, rest...)
		cur = parent
	}
	if len(rest) == 0 {
		return filepath.Clean(cur)
	}
	return filepath.Join(append([]string{cur}, rest...)...)
}

func withinRoot(root, target string) bool {
	r := filepath.Clean(root)
	t := filepath.Clean(target)
	return t == r || strings.HasPrefix(t, r+string(filepath.Separator))
}

func samePath(a, b string) bool {
	ea, errA := filepath.EvalSymlinks(a)
	eb, errB := filepath.EvalSymlinks(b)
	if errA == nil && errB == nil {
		return filepath.Clean(ea) == filepath.Clean(eb)
	}
	return filepath.Clean(a) == filepath.Clean(b)
}
