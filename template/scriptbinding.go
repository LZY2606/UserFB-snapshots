// Copyright (c) 2026 The Go Authors. All rights reserved.
//
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file or at
// https://developers.google.com/open-source/licenses/bsd

package template

import (
	"fmt"
	"io"

	"github.com/google/safehtml"
)

// scriptBindingData carries a binding's frozen values into the escaping
// pipeline. The URL stays a safehtml.TrustedResourceURL so it is serialized by
// the existing TrustedResourceURL sanitizer (query parameters and line
// continuations included), while the digest is HTML-escaped as ordinary text.
type scriptBindingData struct {
	URL    safehtml.TrustedResourceURL
	Digest string
}

// scriptBindingTemplate renders one script element from a frozen
// ScriptBinding. It is parsed once and, like all Templates in this package,
// passes every action through the contextual sanitizers at execution time. The
// attribute order is src, integrity, crossorigin.
var scriptBindingTemplate = Must(New("scriptbinding").Parse(
	`<script src="{{.URL}}" integrity="sha384-{{.Digest}}" crossorigin="anonymous"></script>`))

// ExecuteScriptBinding writes the complete <script> element bound to b in a
// single call: the binding's frozen TrustedResourceURL is rendered as src, its
// SHA-384 digest with the "sha384-" prefix as integrity, and
// crossorigin="anonymous". All three attributes come from the same immutable
// binding, so a release switch cannot pair a new URL with a stale digest.
//
// Rendering goes through the package's safe template write path: the URL is
// serialized by the TrustedResourceURL sanitizer and every other value is
// HTML-escaped. An error from w is returned unchanged. ExecuteScriptBinding
// returns an error if b is the zero ScriptBinding.
func ExecuteScriptBinding(w io.Writer, b safehtml.ScriptBinding) error {
	if b == (safehtml.ScriptBinding{}) {
		return fmt.Errorf("template: cannot execute a zero safehtml.ScriptBinding")
	}
	return scriptBindingTemplate.Execute(w, scriptBindingData{
		URL:    b.URL(),
		Digest: b.SHA384Base64(),
	})
}
