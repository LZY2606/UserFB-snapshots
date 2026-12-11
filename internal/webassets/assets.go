// Package webassets embeds the static, dependency-free web UI so the
// server is a single self-contained binary.
package webassets

import "embed"

//go:embed all:static
var FS embed.FS
