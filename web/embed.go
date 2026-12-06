package web

import "embed"

// FS 把浏览器界面与内置示例动作打包进二进制，
// 使 `debuglab serve` 在任意工作目录下都能提供完整应用。
//
//go:embed index.html styles.css app.js examples
var FS embed.FS
