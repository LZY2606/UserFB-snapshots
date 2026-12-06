// Package webassets 用 go:embed 把浏览器端文件内嵌进服务端二进制。
package webassets

import "embed"

// FS 是内嵌前端资源的根文件系统，web/ 下为实际文件。
//
//go:embed web
var FS embed.FS
