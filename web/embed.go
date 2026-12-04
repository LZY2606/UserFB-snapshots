// Package webassets embeds the native browser editor (HTML/CSS/ES modules)
// into the Go binary so `borrowcheck serve` works from any working directory.
package webassets

import "embed"

// FS contains the static editor assets at the module root of this package.
//
//go:embed index.html styles.css canonical.mjs replay.mjs editor-core.mjs app.mjs
var FS embed.FS
