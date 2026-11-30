// Copyright (c) 2026 The Go Authors. All rights reserved.
//
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file or at
// https://developers.google.com/open-source/licenses/bsd

package tasksupport

import (
	"bytes"
	"crypto/sha512"
	"encoding/base64"
	"errors"
	"strings"
	"testing"

	"github.com/google/safehtml"
	"github.com/google/safehtml/task_support/taskcheck"
	"github.com/google/safehtml/template"
	"github.com/google/safehtml/uncheckedconversions"
)

// digestOf is a local, offline stand-in for a published SRI digest: no script
// is ever fetched in these tests.
func digestOf(text string) string {
	sum := sha512.Sum384([]byte(text))
	return base64.StdEncoding.EncodeToString(sum[:])
}

func expectedScript(src, digest string) string {
	return `<script src="` + src + `" integrity="sha384-` + digest + `" crossorigin="anonymous"></script>`
}

// failWriter always fails with its sentinel error, to verify that the safe
// template write path preserves ordinary writer errors.
type failWriter struct{ err error }

func (w failWriter) Write(p []byte) (int, error) { return 0, w.err }

// manifestOne is the first offline synthetic release snapshot: two resources
// plus an explicit alias pointing at the same address with matching metadata.
func manifestOne() ([]safehtml.ResourceEntry, string, string) {
	appDigest := digestOf("app-bundle-release-1")
	vendorDigest := digestOf("vendor-bundle-release-1")
	app := safehtml.ResourceEntry{
		Name:         "app",
		Version:      "2026.1",
		URL:          safehtml.TrustedResourceURLFromConstant("/static/app.js"),
		SHA384Base64: appDigest,
	}
	entries := []safehtml.ResourceEntry{
		app,
		{
			Name:         "vendor",
			Version:      "2026.1",
			URL:          safehtml.TrustedResourceURLFromConstant("/static/vendor.js"),
			SHA384Base64: vendorDigest,
		},
		// Different logical name, same address: allowed because Version and
		// SHA384Base64 match the "app" entry exactly.
		{
			Name:         "app-alias",
			Version:      "2026.1",
			URL:          safehtml.TrustedResourceURLFromConstant("/static/app.js"),
			SHA384Base64: appDigest,
		},
	}
	return entries, appDigest, vendorDigest
}

// manifestTwo is the second release snapshot for the same logical names.
func manifestTwo() string {
	return digestOf("app-bundle-release-2")
}

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		items, appDigest, vendorDigest := manifestOne()
		manifest, err := safehtml.NewResourceManifest(items)
		c.Check(err == nil, "consistent synthetic manifest accepted: %v", err)

		appBinding, err := manifest.Script("app")
		c.Check(err == nil, "binding looked up by logical name: %v", err)
		c.Check(appBinding.Name() == "app" && appBinding.Version() == "2026.1" &&
			appBinding.SHA384Base64() == appDigest &&
			appBinding.URL().String() == "/static/app.js", "binding exposes frozen entry fields")

		var out bytes.Buffer
		err = template.ExecuteScriptBinding(&out, appBinding)
		want := expectedScript("/static/app.js", appDigest)
		c.Check(err == nil && out.String() == want, "one binding renders src, integrity and crossorigin together; got %q", out.String())

		// The same frozen binding rendered through a locally parsed template via
		// template.Execute must produce the identical element.
		local, err := template.New("local").Parse(
			`<script src="{{.URL}}" integrity="sha384-{{.Digest}}" crossorigin="anonymous"></script>`)
		c.Check(err == nil, "local binding template parsed: %v", err)
		var localOut bytes.Buffer
		c.Check(local.Execute(&localOut, struct {
			URL    safehtml.TrustedResourceURL
			Digest string
		}{appBinding.URL(), appBinding.SHA384Base64()}) == nil && localOut.String() == want,
			"local template.Execute renders the same binding")

		// Attributes must be emitted in the required order.
		rendered := out.String()
		iSrc := strings.Index(rendered, "src=")
		iIntegrity := strings.Index(rendered, "integrity=")
		iCross := strings.Index(rendered, "crossorigin=")
		c.Check(iSrc >= 0 && iSrc < iIntegrity && iIntegrity < iCross, "attribute order is src, integrity, crossorigin")
		c.Check(strings.HasPrefix(rendered, "<script ") && strings.HasSuffix(rendered, "></script>"), "output is a complete script element")

		// The consistent alias resolves to the exact same rendering.
		aliasBinding, err := manifest.Script("app-alias")
		c.Check(err == nil, "consistent alias binding available: %v", err)
		var aliasOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&aliasOut, aliasBinding) == nil && aliasOut.String() == want,
			"alias of the same address renders the same binding")

		vendorBinding, err := manifest.Script("vendor")
		c.Check(err == nil, "second resource binding available: %v", err)
		var vendorOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&vendorOut, vendorBinding) == nil &&
			vendorOut.String() == expectedScript("/static/vendor.js", vendorDigest),
			"independent resource renders its own digest")

		// Switching to the second snapshot changes what a fresh lookup renders.
		nextDigest := manifestTwo()
		nextManifest, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{{
			Name:         "app",
			Version:      "2026.2",
			URL:          safehtml.TrustedResourceURLFromConstant("/static/app-v2.js"),
			SHA384Base64: nextDigest,
		}})
		c.Check(err == nil, "second snapshot manifest accepted: %v", err)
		nextBinding, err := nextManifest.Script("app")
		c.Check(err == nil, "binding from new snapshot available: %v", err)
		var nextOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&nextOut, nextBinding) == nil, "new snapshot renders")
		c.Check(nextOut.String() == expectedScript("/static/app-v2.js", nextDigest), "new snapshot has new url and digest")
		c.Check(nextOut.String() != want, "release switch changes the rendered snapshot")

		// A binding handed out before the switch keeps rendering its own version.
		var staleOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&staleOut, appBinding) == nil && staleOut.String() == want,
			"previously issued binding stays pinned to its frozen version")

		// Mutating the slice passed to the constructor cannot reach the frozen manifest.
		items[0] = safehtml.ResourceEntry{
			Name:         "app",
			Version:      "tampered",
			URL:          safehtml.TrustedResourceURLFromConstant("/static/tampered.js"),
			SHA384Base64: digestOf("tampered"),
		}
		items = append(items, safehtml.ResourceEntry{Name: "late", Version: "late", URL: safehtml.TrustedResourceURLFromConstant("/late.js"), SHA384Base64: appDigest})
		postMutation, err := manifest.Script("app")
		c.Check(err == nil, "binding still resolves after caller mutates input slice: %v", err)
		var mutatedOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&mutatedOut, postMutation) == nil && mutatedOut.String() == want,
			"input slice changes do not alter the frozen manifest")
		_, err = manifest.Script("late")
		c.Check(err != nil, "entries appended to the caller slice do not leak into the manifest")

		// Zero manifest and unknown names are explicit errors, not silent empty output.
		var zeroManifest safehtml.ResourceManifest
		_, err = zeroManifest.Script("app")
		c.Check(err != nil, "zero ResourceManifest rejects lookups")
		_, err = manifest.Script("does-not-exist")
		c.Check(err != nil, "unknown logical name rejected")
		emptyManifest, err := safehtml.NewResourceManifest(nil)
		c.Check(err == nil, "empty item list constructs an empty manifest: %v", err)
		_, err = emptyManifest.Script("app")
		c.Check(err != nil, "empty manifest rejects lookups")

		// The zero binding cannot be rendered.
		c.Check(template.ExecuteScriptBinding(&bytes.Buffer{}, safehtml.ScriptBinding{}) != nil,
			"zero ScriptBinding rejected at render time")

		// Ordinary writer errors survive the safe write path.
		marker := errors.New("synthetic writer failure")
		c.Check(errors.Is(template.ExecuteScriptBinding(failWriter{err: marker}, appBinding), marker),
			"writer error is propagated unchanged")

		// Query parameters and line continuations still go through the existing
		// safe-type serialization pipeline.
		queryURL := safehtml.TrustedResourceURLWithParams(
			safehtml.TrustedResourceURLFromConstant("/static/track.js"),
			map[string]string{"lang": "en", "v": "1"})
		continueURL := uncheckedconversions.TrustedResourceURLFromStringKnownToSatisfyTypeContract("/static/split\napp.js")
		serialized, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{
			{Name: "tracked", Version: "2026.1", URL: queryURL, SHA384Base64: appDigest},
			{Name: "split", Version: "2026.1", URL: continueURL, SHA384Base64: appDigest},
		})
		c.Check(err == nil, "manifest with derived URLs accepted: %v", err)
		trackedBinding, err := serialized.Script("tracked")
		c.Check(err == nil, "query-parameter binding available: %v", err)
		var queryOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&queryOut, trackedBinding) == nil &&
			strings.Contains(queryOut.String(), `src="/static/track.js?lang=en&amp;v=1"`),
			"query params are sorted and serialized by the existing URL safe type; got %q", queryOut.String())
		splitBinding, err := serialized.Script("split")
		c.Check(err == nil, "line-continuation binding available: %v", err)
		var splitOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&splitOut, splitBinding) == nil, "line-continuation binding renders")
		c.Check(strings.Contains(splitOut.String(), `src="/static/split%0aapp.js"`) &&
			!strings.Contains(splitOut.String(), "\n"),
			"line continuation is percent-escaped by the existing write path; got %q", splitOut.String())

		// The plain TrustedResourceURL still works unchanged in other template
		// contexts rendered through a local template.Execute.
		legacy, err := template.New("legacy").Parse(`<script src="{{.}}"></script>`)
		c.Check(err == nil, "local legacy template parsed: %v", err)
		var legacyOut bytes.Buffer
		c.Check(legacy.Execute(&legacyOut, appBinding.URL()) == nil &&
			legacyOut.String() == `<script src="/static/app.js"></script>`,
			"TrustedResourceURL serialization outside bindings is unchanged")
	})
}

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		appDigest := digestOf("app-bundle-release-1")
		otherDigest := digestOf("a-different-artifact")
		app := safehtml.ResourceEntry{
			Name:         "app",
			Version:      "2026.1",
			URL:          safehtml.TrustedResourceURLFromConstant("/static/app.js"),
			SHA384Base64: appDigest,
		}

		// Repeated logical names are rejected as a batch.
		dup := app
		dup.URL = safehtml.TrustedResourceURLFromConstant("/static/other.js")
		dup.SHA384Base64 = otherDigest
		rejected, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{app, dup})
		c.Check(err != nil, "duplicate logical name rejected")
		_, err = rejected.Script("app")
		c.Check(err != nil, "rejected batch yields a manifest with no usable bindings")

		// Same address, different names, conflicting digest: whole batch rejected.
		conflictingDigest := app
		conflictingDigest.Name = "app-alias"
		conflictingDigest.SHA384Base64 = otherDigest
		rejected, err = safehtml.NewResourceManifest([]safehtml.ResourceEntry{app, conflictingDigest})
		c.Check(err != nil, "same-address aliases with conflicting digests rejected")
		_, err = rejected.Script("app")
		c.Check(err != nil, "digest conflict rejects the entire batch, not just the alias")

		// Same address, different names, conflicting version: also rejected.
		conflictingVersion := app
		conflictingVersion.Name = "app-alias"
		conflictingVersion.Version = "2099.9"
		rejected, err = safehtml.NewResourceManifest([]safehtml.ResourceEntry{app, conflictingVersion})
		c.Check(err != nil, "same-address aliases with conflicting versions rejected")
		_, err = rejected.Script("app-alias")
		c.Check(err != nil, "version conflict rejects the entire batch")

		// The boundary of what is allowed: identical address, version and digest.
		consistentAlias := app
		consistentAlias.Name = "app-alias"
		accepted, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{app, consistentAlias})
		c.Check(err == nil, "consistent same-address alias accepted: %v", err)
		aliasBinding, err := accepted.Script("app-alias")
		c.Check(err == nil, "accepted alias resolves: %v", err)
		var aliasOut bytes.Buffer
		c.Check(template.ExecuteScriptBinding(&aliasOut, aliasBinding) == nil &&
			aliasOut.String() == expectedScript("/static/app.js", appDigest),
			"accepted alias renders the shared resource")

		// Field-level validation: every missing field is rejected.
		base := app
		emptyName := base
		emptyName.Name = ""
		emptyVersion := base
		emptyVersion.Version = ""
		emptyDigest := base
		emptyDigest.SHA384Base64 = ""
		emptyURL := base
		emptyURL.URL = safehtml.TrustedResourceURL{}
		for label, entry := range map[string]safehtml.ResourceEntry{
			"empty name":    emptyName,
			"empty version": emptyVersion,
			"empty digest":  emptyDigest,
			"empty url":     emptyURL,
		} {
			_, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{entry})
			c.Check(err != nil, "entry with %s rejected", label)
		}

		// Digest must be canonical standard base64 of exactly a SHA-384 length.
		raw384 := sha512.Sum384([]byte("app-bundle-release-1"))
		wrongLength := base64.StdEncoding.EncodeToString(raw384[:32]) // decodes, but only 32 bytes
		// 48 bytes is divisible by 3, so canonical standard base64 of a SHA-384
		// digest carries no padding; use the URL-safe alphabet to build a spelling
		// that is non-canonical for standard base64.
		probe := make([]byte, sha512.Size384)
		for i := range probe {
			probe[i] = 0xfb // standard-alphabet encoding starts with "+/".
		}
		urlAlphabet := strings.NewReplacer("+", "-", "/", "_").Replace(base64.StdEncoding.EncodeToString(probe))
		for label, digest := range map[string]string{
			"not base64":           "not base64!",
			"wrong decoded length": wrongLength,
			"url-safe alphabet":    urlAlphabet,
			"leading whitespace":   " " + appDigest,
		} {
			bad := app
			bad.Name = "bad-" + strings.ReplaceAll(label, " ", "-")
			bad.SHA384Base64 = digest
			_, err := safehtml.NewResourceManifest([]safehtml.ResourceEntry{bad})
			c.Check(err != nil, "digest with %s rejected", label)
		}

		// A canonical, correctly sized digest still succeeds, proving the
		// rejections above are about the digest contract rather than over-rejection.
		_, err = safehtml.NewResourceManifest([]safehtml.ResourceEntry{app})
		c.Check(err == nil, "canonical SHA-384 standard base64 digest accepted: %v", err)
	})
}
