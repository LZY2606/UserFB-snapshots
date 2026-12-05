// Package web embeds the browser UI so the compiled server is a single
// offline binary. No external fonts, scripts or services are used.
package web

import "embed"

//go:embed index.html app.js styles.css
var FS embed.FS
