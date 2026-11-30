package m3u8

/*
 Part of M3U8 parser & generator library.
 This file implements content steering pathway planning as described in
 the HLS Content Steering specification (EXT-X-CONTENT-STEERING).

 Copyright 2013-2025 The Project Developers.
 See the AUTHORS and LICENSE files at the top-level directory of this distribution
 and at https://github.com/grafov/m3u8/

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"sort"
	"strings"
)

// PathwayPlan is the result of PlanPathway. It identifies the selected
// pathway and the absolute URLs of the chosen variant and (optionally)
// the chosen rendition.
type PathwayPlan struct {
	PathwayID    string
	VariantURL   string
	RenditionURL string
}

// defaultPathwayID is the pathway assigned to variants (and variants of
// clones) that do not carry a PATHWAY-ID attribute.
const defaultPathwayID = "."

// steeringManifest is the subset of the content steering manifest used
// for pathway planning.
type steeringManifest struct {
	Version         int             `json:"VERSION"`
	PathwayPriority []string        `json:"PATHWAY-PRIORITY"`
	PathwayClones   []steeringClone `json:"PATHWAY-CLONES"`
}

type steeringClone struct {
	BaseID         string                 `json:"BASE-ID"`
	ID             string                 `json:"ID"`
	URIReplacement steeringURIReplacement `json:"URI-REPLACEMENT"`
}

type steeringURIReplacement struct {
	Host   string            `json:"HOST"`
	Params map[string]string `json:"PARAMS"`
}

type cloneDefinition struct {
	baseID string
	id     string
	host   string
	params map[string]string
}

// pathwaySource is a real pathway in the playlist together with the
// chain of clone URI replacements (base first) that lead to it.
type pathwaySource struct {
	realID       string
	replacements []*cloneDefinition
}

type steeringResolver struct {
	real   map[string][]*Variant
	clones map[string]*cloneDefinition
	memo   map[string]*pathwaySource
}

// PlanPathway selects a pathway for the requested stable variant and
// stable rendition according to the content steering manifest.
//
// The master playlist and its URIs are never modified and no network
// requests are made. Relative URIs are resolved against base. Failed
// pathways listed in the failed map are not selected.
func PlanPathway(master *MasterPlaylist, base *url.URL, manifest []byte, variantID, renditionID string, failed map[string]bool) (PathwayPlan, error) {
	if master == nil {
		return PathwayPlan{}, errors.New("content steering: nil master playlist")
	}

	var sm steeringManifest
	if err := json.Unmarshal(manifest, &sm); err != nil {
		return PathwayPlan{}, fmt.Errorf("content steering: invalid manifest: %v", err)
	}
	if sm.Version != 1 {
		return PathwayPlan{}, fmt.Errorf("content steering: unsupported VERSION %d", sm.Version)
	}
	if sm.PathwayPriority == nil {
		return PathwayPlan{}, errors.New("content steering: PATHWAY-PRIORITY is missing")
	}

	resolver, err := newSteeringResolver(master, sm)
	if err != nil {
		return PathwayPlan{}, err
	}

	if err := resolver.validateStableIDs(master); err != nil {
		return PathwayPlan{}, err
	}

	seen := make(map[string]bool)
	for _, pathwayID := range sm.PathwayPriority {
		if seen[pathwayID] {
			continue
		}
		seen[pathwayID] = true

		if failed[pathwayID] {
			continue
		}

		source, known, err := resolver.resolve(pathwayID, make(map[string]bool))
		if err != nil {
			return PathwayPlan{}, err
		}
		if !known {
			// A priority entry that names no pathway in the playlist is skipped.
			continue
		}

		variant := selectVariant(resolver.real[source.realID], variantID)
		if variant == nil {
			// This pathway has no variant with the requested stable ID.
			continue
		}

		var rendition *Alternative
		if renditionID != "" {
			rendition = selectRendition(variant, renditionID)
			if rendition == nil {
				// This pathway has no matching rendition in the variant's
				// AUDIO group.
				continue
			}
		}

		variantURL, err := resolvePathwayURL(base, variant.URI, source.replacements)
		if err != nil {
			return PathwayPlan{}, err
		}
		renditionURL := ""
		if rendition != nil && rendition.URI != "" {
			renditionURL, err = resolvePathwayURL(base, rendition.URI, source.replacements)
			if err != nil {
				return PathwayPlan{}, err
			}
		}

		return PathwayPlan{
			PathwayID:    pathwayID,
			VariantURL:   variantURL,
			RenditionURL: renditionURL,
		}, nil
	}

	return PathwayPlan{}, fmt.Errorf("content steering: no available pathway for variant %q rendition %q", variantID, renditionID)
}

// newSteeringResolver builds the pathway and clone tables and validates
// clone declarations (duplicate IDs, collisions with real pathways,
// unknown base pathways and cycles).
func newSteeringResolver(master *MasterPlaylist, sm steeringManifest) (*steeringResolver, error) {
	r := &steeringResolver{
		real:   make(map[string][]*Variant),
		clones: make(map[string]*cloneDefinition),
		memo:   make(map[string]*pathwaySource),
	}

	for _, variant := range master.Variants {
		if variant == nil {
			continue
		}
		pathwayID := variant.PathwayID
		if pathwayID == "" {
			pathwayID = defaultPathwayID
		}
		r.real[pathwayID] = append(r.real[pathwayID], variant)
	}

	for i := range sm.PathwayClones {
		decl := sm.PathwayClones[i]
		if decl.ID == "" {
			return nil, errors.New("content steering: clone with empty ID")
		}
		if _, exists := r.clones[decl.ID]; exists {
			return nil, fmt.Errorf("content steering: duplicate clone ID %q", decl.ID)
		}
		if _, exists := r.real[decl.ID]; exists {
			return nil, fmt.Errorf("content steering: clone ID %q conflicts with an existing pathway", decl.ID)
		}
		clone := &cloneDefinition{
			baseID: decl.BaseID,
			id:     decl.ID,
			host:   decl.URIReplacement.Host,
			params: decl.URIReplacement.Params,
		}
		r.clones[decl.ID] = clone
	}

	// Validate every clone, which catches unknown bases and cycles even for
	// clones that are not referenced by PATHWAY-PRIORITY.
	for i := range sm.PathwayClones {
		if _, _, err := r.resolve(sm.PathwayClones[i].ID, make(map[string]bool)); err != nil {
			return nil, err
		}
	}

	return r, nil
}

// resolve resolves a pathway ID to a real pathway plus the clone
// replacement chain. The boolean result is false when the ID names
// neither a real pathway nor a clone.
func (r *steeringResolver) resolve(id string, stack map[string]bool) (*pathwaySource, bool, error) {
	if _, ok := r.real[id]; ok {
		return &pathwaySource{realID: id}, true, nil
	}

	clone, ok := r.clones[id]
	if !ok {
		return nil, false, nil
	}

	if stack[id] {
		return nil, true, fmt.Errorf("content steering: clone cycle involving %q", id)
	}
	if source, done := r.memo[id]; done {
		return source, true, nil
	}

	stack[id] = true
	base, known, err := r.resolve(clone.baseID, stack)
	delete(stack, id)
	if err != nil {
		return nil, true, err
	}
	if !known {
		return nil, true, fmt.Errorf("content steering: clone %q has unknown BASE-ID %q", id, clone.baseID)
	}

	replacements := make([]*cloneDefinition, 0, len(base.replacements)+1)
	replacements = append(replacements, base.replacements...)
	replacements = append(replacements, clone)

	source := &pathwaySource{realID: base.realID, replacements: replacements}
	r.memo[id] = source
	return source, true, nil
}

// validateStableIDs rejects ambiguous stable IDs on a single pathway.
// The same declaration attached to a variant more than once counts once;
// only distinct declarations are ambiguous.
func (r *steeringResolver) validateStableIDs(master *MasterPlaylist) error {
	pathwayIDs := make([]string, 0, len(r.real))
	for pathwayID := range r.real {
		pathwayIDs = append(pathwayIDs, pathwayID)
	}
	sort.Strings(pathwayIDs)

	for _, pathwayID := range pathwayIDs {
		seenVariants := make(map[*Variant]bool)
		byStableID := make(map[string]*Variant)
		for _, variant := range r.real[pathwayID] {
			if variant == nil || seenVariants[variant] {
				continue
			}
			seenVariants[variant] = true
			if variant.StableVariantID == "" {
				continue
			}
			if _, exists := byStableID[variant.StableVariantID]; exists {
				return fmt.Errorf("content steering: ambiguous STABLE-VARIANT-ID %q on pathway %q", variant.StableVariantID, pathwayID)
			}
			byStableID[variant.StableVariantID] = variant
		}
	}

	seenAlternatives := make(map[*Alternative]bool)
	type renditionKey struct {
		mediaType string
		groupID   string
		stableID  string
	}
	byRendition := make(map[renditionKey]bool)
	for _, variant := range master.Variants {
		if variant == nil {
			continue
		}
		for _, alt := range variant.Alternatives {
			if alt == nil || seenAlternatives[alt] {
				continue
			}
			seenAlternatives[alt] = true
			if alt.StableRenditionID == "" {
				continue
			}
			key := renditionKey{alt.Type, alt.GroupId, alt.StableRenditionID}
			if byRendition[key] {
				return fmt.Errorf("content steering: ambiguous STABLE-RENDITION-ID %q in %s group %q", alt.StableRenditionID, alt.Type, alt.GroupId)
			}
			byRendition[key] = true
		}
	}

	return nil
}

// selectVariant returns the variant with the requested stable ID or nil.
func selectVariant(variants []*Variant, stableID string) *Variant {
	seen := make(map[*Variant]bool)
	for _, variant := range variants {
		if variant == nil || seen[variant] {
			continue
		}
		seen[variant] = true
		if variant.StableVariantID == stableID {
			return variant
		}
	}
	return nil
}

// selectRendition returns the AUDIO rendition with the requested stable
// ID that belongs to the variant's AUDIO group, or nil.
func selectRendition(variant *Variant, stableID string) *Alternative {
	if variant.Audio == "" {
		return nil
	}
	seen := make(map[*Alternative]bool)
	for _, alt := range variant.Alternatives {
		if alt == nil || seen[alt] {
			continue
		}
		seen[alt] = true
		if alt.Type != "AUDIO" || alt.GroupId != variant.Audio {
			continue
		}
		if alt.StableRenditionID == stableID {
			return alt
		}
	}
	return nil
}

// resolvePathwayURL resolves a relative URI against the master URL and
// applies clone URI replacements in order.
func resolvePathwayURL(base *url.URL, rawURI string, replacements []*cloneDefinition) (string, error) {
	if base == nil {
		base = &url.URL{}
	}
	ref, err := url.Parse(rawURI)
	if err != nil {
		return "", fmt.Errorf("content steering: invalid URI %q: %v", rawURI, err)
	}
	resolved := base.ResolveReference(ref)
	for _, replacement := range replacements {
		applyURIReplacement(resolved, replacement)
	}
	return resolved.String(), nil
}

// applyURIReplacement rewrites the host and the named query parameters of
// u. Other query parameters and the path are preserved.
func applyURIReplacement(u *url.URL, replacement *cloneDefinition) {
	if replacement == nil {
		return
	}
	if replacement.host != "" {
		u.Host = replacement.host
	}
	if len(replacement.params) == 0 {
		return
	}

	var segments []string
	if u.RawQuery != "" {
		segments = strings.Split(u.RawQuery, "&")
	}

	applied := make(map[string]bool, len(replacement.params))
	out := make([]string, 0, len(segments)+len(replacement.params))
	for _, segment := range segments {
		if segment == "" {
			continue
		}
		rawKey := segment
		if i := strings.IndexByte(segment, '='); i >= 0 {
			rawKey = segment[:i]
		}
		key := rawKey
		if decoded, err := url.QueryUnescape(rawKey); err == nil {
			key = decoded
		}
		if value, ok := replacement.params[key]; ok {
			if !applied[key] {
				out = append(out, url.QueryEscape(key)+"="+url.QueryEscape(value))
				applied[key] = true
			}
			continue
		}
		out = append(out, segment)
	}

	missing := make([]string, 0, len(replacement.params))
	for key := range replacement.params {
		if !applied[key] {
			missing = append(missing, key)
		}
	}
	sort.Strings(missing)
	for _, key := range missing {
		out = append(out, url.QueryEscape(key)+"="+url.QueryEscape(replacement.params[key]))
	}

	u.RawQuery = strings.Join(out, "&")
}
