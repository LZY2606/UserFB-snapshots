package main

import "embed"

// webFS holds the native-browser UI. No framework and no external requests.
//
//go:embed web
var webFS embed.FS
