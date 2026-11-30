// Copyright (c) 2026 The Go Authors. All rights reserved.
//
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file or at
// https://developers.google.com/open-source/licenses/bsd

package safehtml

import (
	"crypto/sha512"
	"encoding/base64"
	"fmt"
)

// ResourceEntry describes one versioned, integrity-protected resource within a
// ResourceManifest.
//
// Name is the logical resource name used to look the resource up, URL is its
// trusted location, SHA384Base64 is the standard base64 encoding of the
// resource's SHA-384 digest, and Version identifies the resource revision.
type ResourceEntry struct {
	Name         string
	SHA384Base64 string
	Version      string
	URL          TrustedResourceURL
}

// ResourceManifest is an immutable collection of versioned, integrity-protected
// resources. Its entries are validated and frozen by NewResourceManifest; a
// ResourceManifest cannot be modified afterwards, and bindings handed out by
// Script keep rendering their own frozen version even after the application has
// switched to a different manifest.
//
// The zero value is a valid, empty manifest that reports an error on every
// Script lookup.
type ResourceManifest struct {
	// entries maps logical resource names to frozen entries. The map is owned
	// exclusively by the manifest and never exposed, so callers cannot mutate it.
	entries map[string]ResourceEntry
}

// NewResourceManifest validates items and freezes them into an immutable
// ResourceManifest. The whole batch is rejected if any entry:
//   - has an empty Name, Version or SHA384Base64, or a zero TrustedResourceURL,
//   - carries a SHA384Base64 that is not canonical standard base64 encoding
//     exactly sha512.Size384 bytes (the length of a SHA-384 digest),
//   - repeats a logical Name already used by another entry, or
//   - points at the same TrustedResourceURL address as an entry with a
//     different Name but declares a different Version or SHA384Base64.
//
// Distinct Names may explicitly alias the same TrustedResourceURL as long as
// they declare the same Version and SHA384Base64. The returned manifest does
// not retain items, so later changes to the caller's slice cannot affect it.
func NewResourceManifest(items []ResourceEntry) (ResourceManifest, error) {
	entries := make(map[string]ResourceEntry, len(items))
	// byURL records the first entry referencing each URL address so that
	// aliases of the same address can be checked for consistent declarations.
	byURL := make(map[string]ResourceEntry, len(items))
	for i, item := range items {
		if item.Name == "" {
			return ResourceManifest{}, fmt.Errorf("safehtml: resource entry %d has an empty Name", i)
		}
		if item.Version == "" {
			return ResourceManifest{}, fmt.Errorf("safehtml: resource entry %q has an empty Version", item.Name)
		}
		if item.URL.String() == "" {
			return ResourceManifest{}, fmt.Errorf("safehtml: resource entry %q has an empty URL", item.Name)
		}
		if err := validateSHA384Base64(item.Name, item.SHA384Base64); err != nil {
			return ResourceManifest{}, err
		}
		if _, exists := entries[item.Name]; exists {
			return ResourceManifest{}, fmt.Errorf("safehtml: duplicate resource entry Name %q", item.Name)
		}
		if existing, aliased := byURL[item.URL.String()]; aliased {
			if existing.Name != item.Name && (existing.Version != item.Version || existing.SHA384Base64 != item.SHA384Base64) {
				return ResourceManifest{}, fmt.Errorf(
					"safehtml: resource entries %q and %q share URL %q but declare inconsistent Version or SHA384Base64",
					existing.Name, item.Name, item.URL.String())
			}
		} else {
			byURL[item.URL.String()] = item
		}
		entries[item.Name] = item
	}
	return ResourceManifest{entries: entries}, nil
}

// validateSHA384Base64 reports whether digest is the canonical RFC 4648
// standard-base64 spelling (as produced by base64.StdEncoding) of exactly
// sha512.Size384 bytes, the length of a SHA-384 digest.
func validateSHA384Base64(name, digest string) error {
	if digest == "" {
		return fmt.Errorf("safehtml: resource entry %q has an empty SHA384Base64", name)
	}
	raw, err := base64.StdEncoding.Strict().DecodeString(digest)
	if err != nil {
		return fmt.Errorf("safehtml: resource entry %q has a SHA384Base64 that is not standard base64: %w", name, err)
	}
	if len(raw) != sha512.Size384 {
		return fmt.Errorf("safehtml: resource entry %q has a SHA384Base64 decoding to %d bytes, want %d", name, len(raw), sha512.Size384)
	}
	// The decoder tolerates omitted padding and some non-canonical spellings;
	// require the exact canonical standard-base64 spelling of the digest.
	if base64.StdEncoding.EncodeToString(raw) != digest {
		return fmt.Errorf("safehtml: resource entry %q has a non-canonical SHA384Base64 encoding", name)
	}
	return nil
}

// Script returns the immutable executable ScriptBinding registered under name.
// It returns an error if m is the zero manifest or if no entry carries that
// logical Name. The returned binding is a value snapshot: it keeps rendering
// the URL, Version and digest frozen at construction time, regardless of any
// manifest the application switches to afterwards.
func (m ResourceManifest) Script(name string) (ScriptBinding, error) {
	if m.entries == nil {
		return ScriptBinding{}, fmt.Errorf("safehtml: Script(%q) called on a zero ResourceManifest", name)
	}
	entry, ok := m.entries[name]
	if !ok {
		return ScriptBinding{}, fmt.Errorf("safehtml: ResourceManifest has no resource entry named %q", name)
	}
	return ScriptBinding{
		name:    entry.Name,
		version: entry.Version,
		digest:  entry.SHA384Base64,
		url:     entry.URL,
	}, nil
}

// ScriptBinding is an immutable, executable view of one ResourceManifest entry.
// Its fields are unexported so bindings cannot be forged or mutated outside of
// this package; render them through the safehtml/template package.
//
// The zero value is not a valid binding.
type ScriptBinding struct {
	name    string
	version string
	digest  string
	url     TrustedResourceURL
}

// Name returns the binding's logical resource name.
func (b ScriptBinding) Name() string {
	return b.name
}

// Version returns the binding's frozen resource version.
func (b ScriptBinding) Version() string {
	return b.version
}

// SHA384Base64 returns the binding's frozen standard base64 SHA-384 digest.
func (b ScriptBinding) SHA384Base64() string {
	return b.digest
}

// URL returns the binding's frozen TrustedResourceURL.
func (b ScriptBinding) URL() TrustedResourceURL {
	return b.url
}
