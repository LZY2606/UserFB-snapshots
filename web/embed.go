// Package web 内嵌浏览器工作台的静态资源（纯原生 HTML/CSS/JS，无外部依赖）。
package web

import "embed"

//go:embed static
var StaticFS embed.FS
