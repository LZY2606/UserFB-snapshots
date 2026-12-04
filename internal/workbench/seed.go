package workbench

import (
	"io/fs"
	"os"
	"path/filepath"
	"strings"

	"macrobench/assets"
)

// SeedOptions 控制播种行为。
type SeedOptions struct {
	// Force 为 true 时用内置种子覆盖文档/清单/附件/宏样例，
	// 并清空 outputs 与 .workbench（“重置演示环境”）。
	Force bool
}

// EnsureWorkspace 在工作区不存在时播种演示数据并创建运行目录。
func EnsureWorkspace(root string) error {
	return SeedWorkspace(root, SeedOptions{Force: false})
}

// SeedWorkspace 释放内嵌的演示工作区模板。
func SeedWorkspace(root string, opts SeedOptions) error {
	st, err := NewStore(root)
	if err != nil {
		return err
	}
	if err := st.EnsureDirs(); err != nil {
		return err
	}
	if opts.Force {
		// 重置：清掉生成的输出与工作台状态（批准/备份/事务/审计），
		// 随后重新释放种子文件。
		_ = os.RemoveAll(st.OutputsDir())
		_ = os.RemoveAll(st.WBPath())
		if err := st.EnsureDirs(); err != nil {
			return err
		}
	}

	return fs.WalkDir(assets.WorkspaceFS, "workspace", func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() {
			return os.MkdirAll(filepath.Join(root, strings.TrimPrefix(p, "workspace/")), 0o755)
		}
		rel := strings.TrimPrefix(p, "workspace/")
		target := filepath.Join(root, rel)
		if !opts.Force {
			if _, statErr := os.Stat(target); statErr == nil {
				return nil // 保留用户已修改的文件
			}
		}
		b, err := assets.WorkspaceFS.ReadFile(p)
		if err != nil {
			return err
		}
		return AtomicWriteFile(target, b, 0o644)
	})
}
