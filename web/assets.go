// Package web 通过 go:embed 把前端静态资源与内置合成脚本打进二进制，
// 使 `go run .` / 编译后的单文件都能直接提供完整应用。
package web

import "embed"

// FS 根目录即 web/ 目录：index.html、styles.css、app.js、gesture/、scripts/。
//
//go:embed index.html styles.css app.js gesture scripts
var FS embed.FS
