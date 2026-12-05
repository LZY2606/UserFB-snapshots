package web

import "embed"

// FS contains the static two-window application.
//
//go:embed *.html *.js *.css
var FS embed.FS
