// Package web contains the offline browser assets for the simulator.
package web

import (
	"embed"
	"io/fs"
)

//go:embed index.html app.js style.css ui-core.js
var content embed.FS

// Dir returns the embedded assets with web/index.html at the root, which is
// what http.FileServer expects.
func Dir() fs.FS {
	sub, err := fs.Sub(content, ".")
	if err != nil {
		panic(err)
	}
	return sub
}
