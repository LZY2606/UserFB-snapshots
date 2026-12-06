package main

import (
	"io/fs"
	"testing"
)

// The real embedded site (not a test fake) must ship every asset the
// settings page fetches.
func TestEmbeddedWebAssets(t *testing.T) {
	site, err := fs.Sub(webFS, "web")
	if err != nil {
		t.Fatal(err)
	}
	required := []string{
		"index.html",
		"css/app.css",
		"js/app.mjs",
		"js/curve.mjs",
		"js/contact.mjs",
		"js/stroke.mjs",
		"js/replay.mjs",
		"js/api.mjs",
	}
	for _, name := range required {
		if _, err := fs.Stat(site, name); err != nil {
			t.Fatalf("embedded asset %q missing: %v", name, err)
		}
	}
	html, err := fs.ReadFile(site, "index.html")
	if err != nil {
		t.Fatal(err)
	}
	if len(html) == 0 {
		t.Fatal("embedded index.html is empty")
	}
}
