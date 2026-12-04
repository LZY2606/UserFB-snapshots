// Package web embeds the browser application assets.
package web

import "embed"

// Assets holds web/assets, served by the HTTP mode.
//
//go:embed assets
var Assets embed.FS
