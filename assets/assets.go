// Package assets 存放随程序编译进二进制的演示工作区种子数据
// （源文档、文档清单、附件、宏样例）。运行时由 workbench.SeedWorkspace
// 释放到用户指定的工作区目录，因此演示不依赖仓库当前路径。
package assets

import "embed"

//go:embed workspace
var WorkspaceFS embed.FS
