package m3u8

/*
 Part of M3U8 parser & generator library.
 This file defines content steering support (EXT-X-CONTENT-STEERING) and
 pathway planning for master playlists.

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
)

// defaultPathwayID is the pathway identifier implicitly assigned to
// variants that carry no PATHWAY-ID attribute.
const defaultPathwayID = "."

// PathwayPlan is the result of PlanPathway. It points at the selected
// pathway and at the variant (and optional rendition) URLs for it.
type PathwayPlan struct {
	PathwayID    string
	VariantURL   string
	RenditionURL string
}

// steeringManifest is the limited content steering manifest format
// understood by PlanPathway.
type steeringManifest struct {
	Version         int             `json:"VERSION"`
	PathwayPriority []string        `json:"PATHWAY-PRIORITY"`
	PathwayClones   []steeringClone `json:"PATHWAY-CLONES"`
}

type steeringClone struct {
	BaseID         string                  `json:"BASE-ID"`
	ID             string                  `json:"ID"`
	URIReplacement *steeringURIReplacement `json:"URI-REPLACEMENT"`
}

type steeringURIReplacement struct {
	Host   string            `json:"HOST"`
	Params map[string]string `json:"PARAMS"`
}

// cloneChain describes how to derive a clone pathway from a root
// pathway. Replacements are ordered from the root outwards.
type cloneChain struct {
	base         string
	replacements []*steeringURIReplacement
}

// PlanPathway selects a content steering pathway for a variant and an
// optional rendition. The caller supplies the already-decoded master
// playlist, the URL the master was fetched from (used to resolve
// relative URIs), and the raw content steering manifest bytes. No
// network requests are made and neither the master nor its URIs are
// modified.
//
// A variant is identified by its STABLE-VARIANT-ID. If renditionID is
// non-empty the variant must also have an AUDIO rendition with a
// matching STABLE-RENDITION-ID; the rendition's group name may differ
// between pathways. An empty renditionID means no rendition is selected
// and the returned RenditionURL is empty as well.
//
// Pathways are tried in PATHWAY-PRIORITY order. A pathway is skipped
// when it is listed as failed or has no matching variant/rendition. The
// first usable pathway wins.
func PlanPathway(master *MasterPlaylist, base *url.URL, manifest []byte, variantID, renditionID string, failed map[string]bool) (PathwayPlan, error) {
	var plan PathwayPlan

	if master == nil {
		return plan, errors.New("m3u8: nil master playlist")
	}
	if base == nil {
		return plan, errors.New("m3u8: nil base URL")
	}

	var sm steeringManifest
	if err := json.Unmarshal(manifest, &sm); err != nil {
		return plan, fmt.Errorf("m3u8: invalid steering manifest: %w", err)
	}
	if sm.Version != 1 {
		return plan, fmt.Errorf("m3u8: unsupported steering manifest version %d", sm.Version)
	}

	// Which pathways actually exist in the master. Clone BASE-ID links must
	// resolve to one of these (or to another clone).
	known := make(map[string]bool)
	for _, v := range master.Variants {
		if v == nil {
			continue
		}
		known[pathwayOf(v)] = true
	}

	chains, err := indexClones(sm.PathwayClones, known)
	if err != nil {
		return plan, err
	}

	// Index distinct variant declarations by pathway and stable ID, plus
	// the AUDIO rendition declarations per pathway and stable ID. The same
	// declaration reached through several variants is counted once, while
	// independent declarations sharing a stable ID are ambiguous.
	variants := make(map[string]map[string][]*Variant)
	renditions := make(map[string]map[string][]*Alternative)
	for _, v := range master.Variants {
		if v == nil || v.Iframe {
			continue
		}
		pw := pathwayOf(v)
		if variants[pw] == nil {
			variants[pw] = make(map[string][]*Variant)
		}
		variants[pw][v.StableVariantID] = appendUniqueVariant(variants[pw][v.StableVariantID], v)

		for _, alt := range v.Alternatives {
			if alt == nil || alt.Type != "AUDIO" || alt.StableRenditionID == "" {
				continue
			}
			if renditions[pw] == nil {
				renditions[pw] = make(map[string][]*Alternative)
			}
			renditions[pw][alt.StableRenditionID] = appendUniqueAlternative(renditions[pw][alt.StableRenditionID], alt)
		}
	}
	for pw, byID := range variants {
		for id, list := range byID {
			if id != "" && len(list) > 1 {
				return plan, fmt.Errorf("m3u8: ambiguous stable variant id %q in pathway %q", id, pw)
			}
		}
	}
	for pw, byID := range renditions {
		for id, list := range byID {
			if len(list) > 1 {
				return plan, fmt.Errorf("m3u8: ambiguous stable rendition id %q in pathway %q", id, pw)
			}
		}
	}

	for _, pathway := range sm.PathwayPriority {
		if failed != nil && failed[pathway] {
			continue
		}

		// A clone is served from its root pathway's variants, then its URI
		// replacement chain is applied.
		root := pathway
		var chain *cloneChain
		if c, ok := chains[pathway]; ok {
			root = c.base
			chain = c
		}

		variant, err := selectVariant(variants[root], variantID)
		if err != nil {
			return plan, err
		}
		if variant == nil {
			continue
		}

		var rendition *Alternative
		if renditionID != "" {
			rendition, err = selectRendition(renditions[root], variant, renditionID)
			if err != nil {
				return plan, err
			}
			if rendition == nil {
				continue
			}
		}

		variantURL, err := resolvePathwayURL(variant.URI, base, chain)
		if err != nil {
			return plan, err
		}
		plan.PathwayID = pathway
		plan.VariantURL = variantURL
		if rendition != nil {
			renditionURL, err := resolvePathwayURL(rendition.URI, base, chain)
			if err != nil {
				return plan, err
			}
			plan.RenditionURL = renditionURL
		}
		return plan, nil
	}

	return plan, fmt.Errorf("m3u8: no available pathway for variant %q", variantID)
}

// pathwayOf returns the declared pathway of a variant, falling back to
// the default pathway.
func pathwayOf(v *Variant) string {
	if v.PathwayID == "" {
		return defaultPathwayID
	}
	return v.PathwayID
}

func appendUniqueVariant(list []*Variant, v *Variant) []*Variant {
	for _, existing := range list {
		if existing == v {
			return list
		}
	}
	return append(list, v)
}

func appendUniqueAlternative(list []*Alternative, alt *Alternative) []*Alternative {
	for _, existing := range list {
		if existing == alt {
			return list
		}
	}
	return append(list, alt)
}

// indexClones validates the clone list and returns the replacement
// chain for each clone ID. known holds the pathway IDs declared by the
// master/priority list; clone BASE-ID links must resolve to a clone or
// a known pathway.
func indexClones(clones []steeringClone, known map[string]bool) (map[string]*cloneChain, error) {
	byID := make(map[string]*steeringClone, len(clones))
	for i := range clones {
		c := &clones[i]
		if c.ID == "" || c.BaseID == "" {
			return nil, errors.New("m3u8: steering clone missing ID or BASE-ID")
		}
		if _, ok := byID[c.ID]; ok {
			return nil, fmt.Errorf("m3u8: duplicate steering clone %q", c.ID)
		}
		if known[c.ID] {
			return nil, fmt.Errorf("m3u8: steering clone %q conflicts with a declared pathway", c.ID)
		}
		byID[c.ID] = c
	}

	chains := make(map[string]*cloneChain, len(clones))
	for i := range clones {
		id := clones[i].ID
		chain, err := buildChain(id, byID, known, nil)
		if err != nil {
			return nil, err
		}
		chains[id] = chain
	}
	return chains, nil
}

// buildChain walks BASE-ID links from id back to a root pathway and
// returns the replacements ordered from the root outwards.
func buildChain(id string, byID map[string]*steeringClone, known map[string]bool, path []string) (*cloneChain, error) {
	for _, seen := range path {
		if seen == id {
			return nil, fmt.Errorf("m3u8: circular steering clone chain at %q", id)
		}
	}

	clone, isClone := byID[id]
	if !isClone {
		return nil, fmt.Errorf("m3u8: steering clone %q is unknown", id)
	}
	repl := clone.URIReplacement
	if repl == nil {
		repl = &steeringURIReplacement{}
	}

	if _, ok := byID[clone.BaseID]; ok {
		upstream, err := buildChain(clone.BaseID, byID, known, append(path, id))
		if err != nil {
			return nil, err
		}
		upstream.replacements = append(upstream.replacements, repl)
		return upstream, nil
	}

	// The base is not a clone; it must be a pathway that really exists.
	if !known[clone.BaseID] {
		return nil, fmt.Errorf("m3u8: steering clone %q has unknown base %q", id, clone.BaseID)
	}
	return &cloneChain{
		base:         clone.BaseID,
		replacements: []*steeringURIReplacement{repl},
	}, nil
}

// resolvePathwayURL resolves rawURI against base and, when chain is not
// nil, rewrites host and selected query parameters along the chain.
// Unrelated query parameters and the path are preserved.
func resolvePathwayURL(rawURI string, base *url.URL, chain *cloneChain) (string, error) {
	if rawURI == "" {
		return "", errors.New("m3u8: empty URI for selected pathway")
	}
	ref, err := url.Parse(rawURI)
	if err != nil {
		return "", fmt.Errorf("m3u8: invalid URI %q: %w", rawURI, err)
	}
	resolved := base.ResolveReference(ref)

	if chain == nil {
		return resolved.String(), nil
	}

	for _, repl := range chain.replacements {
		if repl == nil {
			continue
		}
		if repl.Host != "" {
			resolved.Host = repl.Host
		}
		if len(repl.Params) > 0 {
			q := resolved.Query()
			for k, v := range repl.Params {
				q.Set(k, v)
			}
			resolved.RawQuery = q.Encode()
		}
	}
	return resolved.String(), nil
}

// selectVariant returns the single variant declaration for a stable ID
// within a pathway. No match returns (nil, nil); more than one distinct
// declaration is an ambiguity error.
func selectVariant(byVariant map[string][]*Variant, variantID string) (*Variant, error) {
	if variantID == "" {
		return nil, nil
	}
	list := byVariant[variantID]
	switch len(list) {
	case 0:
		return nil, nil
	case 1:
		return list[0], nil
	default:
		return nil, fmt.Errorf("m3u8: ambiguous stable variant id %q in pathway", variantID)
	}
}

// selectRendition finds an AUDIO rendition with the requested stable ID
// within a pathway. The group name is not significant. The rendition
// must be reachable from the selected variant. Declaring the same stable
// ID with distinct declarations in one pathway is ambiguous.
func selectRendition(byRendition map[string][]*Alternative, variant *Variant, renditionID string) (*Alternative, error) {
	list := byRendition[renditionID]
	switch len(list) {
	case 0:
		return nil, nil
	case 1:
		for _, alt := range variant.Alternatives {
			if alt == list[0] {
				return list[0], nil
			}
		}
		return nil, nil
	default:
		return nil, fmt.Errorf("m3u8: ambiguous stable rendition id %q in pathway", renditionID)
	}
}
