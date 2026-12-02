// This file is part of CycloneDX Go
//
// Licensed under the Apache License, Version 2.0 (the “License”);
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an “AS IS” BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) OWASP Foundation. All Rights Reserved.

package vexscope

import (
	"sort"
	"strings"

	cdx "github.com/CycloneDX/cyclonedx-go"
)

// Resolution status of a bom-ref lookup inside a single document.
type resolveStatus string

const (
	// resolveOK means the reference names exactly one component entity.
	resolveOK resolveStatus = "ok"
	// resolveNotFound means no component in the document carries the ref.
	resolveNotFound resolveStatus = "not_found"
	// resolveDuplicate means several components in the document carry the same
	// bom-ref; the reference is ambiguous ("引用重名").
	resolveDuplicate resolveStatus = "duplicate_reference"
)

// Digest classification of the unique entity a reference points at.
type digestStatus string

const (
	digestOK       digestStatus = "ok"
	digestConflict digestStatus = "conflicting_sha256"
	digestMissing  digestStatus = "missing_sha256"
	digestInvalid  digestStatus = "invalid_sha256"
)

// indexedComponent links a library component to its position in the document
// tree. Index paths and name paths make nested (including same-named)
// components distinguishable and give auditors an evidence location.
type indexedComponent struct {
	comp      *cdx.Component
	indexPath []int
	namePath  []string
}

// entityIndex resolves bom-ref strings strictly within one CycloneDX document.
// References from another document are never compared against this index: each
// document (inventory and every VEX) gets its own index.
type entityIndex struct {
	byRef map[string][]*indexedComponent
}

// buildIndex walks the BOM's described root component (metadata.component),
// every top-level component and all recursively nested components.
func buildIndex(bom *cdx.BOM) *entityIndex {
	idx := &entityIndex{byRef: make(map[string][]*indexedComponent)}
	if bom == nil {
		return idx
	}

	if bom.Metadata != nil && bom.Metadata.Component != nil {
		root := bom.Metadata.Component
		idx.add(&indexedComponent{
			comp:      root,
			namePath:  []string{root.Name},
			indexPath: nil,
		})
	}

	if bom.Components != nil {
		roots := *bom.Components
		for i := range roots {
			idx.walk(&roots[i], []int{i}, nil)
		}
	}
	return idx
}

func (idx *entityIndex) add(ic *indexedComponent) {
	ref := strings.TrimSpace(ic.comp.BOMRef)
	if ref == "" {
		return
	}
	idx.byRef[ref] = append(idx.byRef[ref], ic)
}

// walk recursively indexes c and its nested components. parentNames carries the
// names of ancestor components so same-named branches stay distinguishable.
func (idx *entityIndex) walk(c *cdx.Component, indexPath []int, parentNames []string) {
	if c == nil {
		return
	}
	namePath := make([]string, 0, len(parentNames)+1)
	namePath = append(namePath, parentNames...)
	namePath = append(namePath, c.Name)

	ic := &indexedComponent{
		comp:      c,
		indexPath: append([]int(nil), indexPath...),
		namePath:  namePath,
	}
	idx.add(ic)

	if c.Components != nil {
		children := *c.Components
		for i := range children {
			childPath := append(append([]int(nil), indexPath...), i)
			idx.walk(&children[i], childPath, namePath)
		}
	}
}

// entityResolution is the result of resolving one reference inside one document.
type entityResolution struct {
	ref          string
	status       resolveStatus
	entities     []*indexedComponent
	entity       *indexedComponent // populated when status == resolveOK
	digest       string            // unique valid lowercase SHA-256 when digestStatus == digestOK
	digestStatus digestStatus
	// digestReason is the distinguishable manual-review code for a digest
	// data-quality problem; empty when the digest is usable.
	digestReason Reason
}

// resolve looks up ref in this document only.
func (idx *entityIndex) resolve(ref string) entityResolution {
	ref = strings.TrimSpace(ref)
	r := entityResolution{ref: ref, digestStatus: digestMissing}

	matches := idx.byRef[ref]
	if ref == "" || len(matches) == 0 {
		r.status = resolveNotFound
		return r
	}
	if len(matches) > 1 {
		r.status = resolveDuplicate
		r.entities = matches
		return r
	}

	ic := matches[0]
	r.status = resolveOK
	r.entity = ic
	r.entities = []*indexedComponent{ic}
	r.digest, r.digestStatus, r.digestReason = classifySHA256(ic.comp)
	return r
}

// classifySHA256 extracts and validates the complete SHA-256 artifact
// digests declared by one component. A usable entity declares exactly one
// distinct, well-formed 64-hex SHA-256 value.
func classifySHA256(c *cdx.Component) (digest string, status digestStatus, reason Reason) {
	values, invalidEntries := sha256Values(c)

	switch {
	case len(values) >= 2:
		// Same entity declares several different SHA-256 digests.
		return "", digestConflict, ReasonConflictingDigests
	case len(values) == 1 && invalidEntries == 0:
		return values[0], digestOK, ""
	case len(values) == 1:
		// One usable digest plus malformed SHA-256 declarations: the entity's
		// digest set is not clean enough to confirm the artifact.
		return "", digestInvalid, ReasonInvalidDigest
	case invalidEntries > 0:
		// A SHA-256 was declared but is not a complete valid digest.
		return "", digestInvalid, ReasonInvalidDigest
	default:
		// No SHA-256 declaration at all (including hash lists with other
		// algorithms only).
		return "", digestMissing, ReasonMissingDigest
	}
}

// sha256Values returns the distinct normalized (lowercase) valid SHA-256 hex
// values and the number of malformed SHA-256 hash entries.
func sha256Values(c *cdx.Component) (valid []string, invalid int) {
	if c == nil || c.Hashes == nil {
		return nil, 0
	}
	seen := make(map[string]struct{})
	for i := range *c.Hashes {
		h := &(*c.Hashes)[i]
		if !strings.EqualFold(strings.TrimSpace(string(h.Algorithm)), string(cdx.HashAlgoSHA256)) {
			continue
		}
		value := strings.TrimSpace(h.Value)
		if !isFullSHA256Hex(value) {
			invalid++
			continue
		}
		normalized := strings.ToLower(value)
		if _, ok := seen[normalized]; ok {
			continue
		}
		seen[normalized] = struct{}{}
		valid = append(valid, normalized)
	}
	sort.Strings(valid)
	return valid, invalid
}

// isFullSHA256Hex reports whether s is a complete 64-character hexadecimal
// SHA-256 digest.
func isFullSHA256Hex(s string) bool {
	if len(s) != 64 {
		return false
	}
	for _, r := range s {
		switch {
		case r >= '0' && r <= '9':
		case r >= 'a' && r <= 'f':
		case r >= 'A' && r <= 'F':
		default:
			return false
		}
	}
	return true
}
