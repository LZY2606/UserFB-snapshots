// Package web 嵌入浏览器工作台的静态资源（原生 HTML/CSS/JS，无外部依赖）。
package web

import "embed"

// FS 包含 index.html、styles.css、app.js。
//
//go:embed index.html styles.css app.js
var FS embed.FS
