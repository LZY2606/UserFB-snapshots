package m3u8

/*
 Part of M3U8 parser & generator library.
 This file implements EXT-X-DEFINE variable declarations and
 expansion of variable references in URI templates.

 Copyright 2013-2019 The Project Developers.
 See the AUTHORS and LICENSE files at the top-level directory of this distribution
 and at https://github.com/grafov/m3u8/

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"errors"
	"fmt"
	"net/url"
	"regexp"
	"strings"
)

// reVariableRef matches a single {$name} variable reference in a URI
// template.
var reVariableRef = regexp.MustCompile(`\{\$([A-Za-z0-9_-]+)\}`)

// ResolveVariables expands EXT-X-DEFINE variable references found in
// the URIs of the master playlist (variants, I-frame variants and
// alternative media renditions). The raw URI templates kept in the URI
// fields are left untouched; expanded results are stored in the
// ResolvedURI fields of the corresponding structures.
//
// Each playlist forms an independent scope: only variables declared by
// the playlist's own EXT-X-DEFINE tags are visible. QUERYPARAM
// variables take their values from the same-named query parameter of
// requestURL, the address the playlist was originally requested from.
//
// Expansion is a single textual pass: variable names introduced by
// substituted values are not expanded again, and percent-encoded
// sequences are copied verbatim without re-encoding. Relative URI
// templates stay relative.
//
// On error (duplicate declaration, missing query parameter, reference
// to an unknown variable) the returned error names the tag where the
// problem was found. The model and every ResolvedURI computed before
// the failure remain usable.
func (p *MasterPlaylist) ResolveVariables(requestURL string) error {
	vars, err := buildVariableMap(p.Defines, requestURL, nil)
	if err != nil {
		return err
	}
	p.resolvedVars = vars

	resolvedAlts := make(map[*Alternative]bool)
	for i, variant := range p.Variants {
		if variant == nil {
			continue
		}
		tag := "EXT-X-STREAM-INF"
		if variant.Iframe {
			tag = "EXT-X-I-FRAME-STREAM-INF"
		}
		if variant.URI != "" {
			resolved, err := expandVariables(tag, variant.URI, vars)
			if err != nil {
				return fmt.Errorf("variant %d: %s", i, err)
			}
			variant.ResolvedURI = resolved
		}
		for _, alt := range variant.Alternatives {
			if alt == nil || resolvedAlts[alt] {
				continue
			}
			resolvedAlts[alt] = true
			if alt.URI == "" {
				continue
			}
			resolved, err := expandVariables("EXT-X-MEDIA", alt.URI, vars)
			if err != nil {
				return fmt.Errorf("variant %d: %s", i, err)
			}
			alt.ResolvedURI = resolved
		}
	}
	return nil
}

// ResolveVariables expands EXT-X-DEFINE variable references found in
// the URIs of the media playlist (segments, EXT-X-MAP and EXT-X-KEY).
// The raw URI templates kept in the URI fields are left untouched;
// expanded results are stored in the ResolvedURI fields of the
// corresponding structures.
//
// The playlist is an independent scope: only its own EXT-X-DEFINE
// declarations are visible. Variables declared with IMPORT are looked
// up in master, which must have been resolved with its own
// ResolveVariables call first; variables are never inherited from the
// master playlist implicitly. QUERYPARAM variables take their values
// from the same-named query parameter of requestURL, the address this
// media playlist was originally requested from.
//
// Expansion is a single textual pass: variable names introduced by
// substituted values are not expanded again, and percent-encoded
// sequences are copied verbatim without re-encoding. Relative URI
// templates stay relative.
//
// On error (duplicate declaration, missing import, missing query
// parameter, reference to an unknown variable) the returned error
// names the tag where the problem was found. The model and every
// ResolvedURI computed before the failure remain usable.
func (p *MediaPlaylist) ResolveVariables(requestURL string, master *MasterPlaylist) error {
	var imported map[string]string
	if master != nil {
		imported = master.variableValues()
	}
	vars, err := buildVariableMap(p.Defines, requestURL, imported)
	if err != nil {
		return err
	}
	p.resolvedVars = vars

	if p.Key != nil && p.Key.URI != "" {
		resolved, err := expandVariables("EXT-X-KEY", p.Key.URI, vars)
		if err != nil {
			return err
		}
		p.Key.ResolvedURI = resolved
	}
	if p.Map != nil && p.Map.URI != "" {
		resolved, err := expandVariables("EXT-X-MAP", p.Map.URI, vars)
		if err != nil {
			return err
		}
		p.Map.ResolvedURI = resolved
	}
	for _, seg := range p.GetAllSegments() {
		if seg == nil {
			continue
		}
		where := fmt.Sprintf("segment %d", seg.SeqId)
		if seg.URI != "" {
			resolved, err := expandVariables(where, seg.URI, vars)
			if err != nil {
				return err
			}
			seg.ResolvedURI = resolved
		}
		if seg.Key != nil && seg.Key.URI != "" && seg.Key != p.Key {
			resolved, err := expandVariables(where+" EXT-X-KEY", seg.Key.URI, vars)
			if err != nil {
				return err
			}
			seg.Key.ResolvedURI = resolved
		}
		if seg.Map != nil && seg.Map.URI != "" && seg.Map != p.Map {
			resolved, err := expandVariables(where+" EXT-X-MAP", seg.Map.URI, vars)
			if err != nil {
				return err
			}
			seg.Map.ResolvedURI = resolved
		}
	}
	return nil
}

// Variables returns the variable values resolved by the last
// successful ResolveVariables call, or nil if the playlist has not
// been resolved yet.
func (p *MasterPlaylist) Variables() map[string]string {
	return p.resolvedVars
}

// Variables returns the variable values resolved by the last
// successful ResolveVariables call, or nil if the playlist has not
// been resolved yet.
func (p *MediaPlaylist) Variables() map[string]string {
	return p.resolvedVars
}

// variableValues returns the resolved variable table of the master
// playlist. If the playlist has not been resolved yet, only the
// static NAME/VALUE declarations are available.
func (p *MasterPlaylist) variableValues() map[string]string {
	if p.resolvedVars != nil {
		return p.resolvedVars
	}
	vars := make(map[string]string, len(p.Defines))
	for _, def := range p.Defines {
		if def != nil && def.Kind == DefineValue {
			vars[def.Name] = def.Value
		}
	}
	return vars
}

// buildVariableMap evaluates the EXT-X-DEFINE declarations of a single
// playlist against the request URL the playlist was fetched with. The
// imported table, when not nil, provides the values for IMPORT
// declarations taken from the master playlist.
func buildVariableMap(defines []*Define, requestURL string, imported map[string]string) (map[string]string, error) {
	vars := make(map[string]string, len(defines))
	var query url.Values
	queryParsed := false
	for _, def := range defines {
		if def == nil {
			continue
		}
		if def.Name == "" {
			return nil, errors.New("EXT-X-DEFINE: variable declaration without a name")
		}
		if _, dup := vars[def.Name]; dup {
			return nil, fmt.Errorf("EXT-X-DEFINE: duplicate declaration of variable %q", def.Name)
		}
		switch def.Kind {
		case DefineQueryParam:
			if !queryParsed {
				u, err := url.Parse(requestURL)
				if err != nil {
					return nil, fmt.Errorf("EXT-X-DEFINE: cannot parse request URL %q: %s", requestURL, err)
				}
				query = u.Query()
				queryParsed = true
			}
			values, present := query[def.Name]
			if !present {
				return nil, fmt.Errorf("EXT-X-DEFINE: QUERYPARAM %q is absent in request URL %q", def.Name, requestURL)
			}
			if len(values) != 1 {
				return nil, fmt.Errorf("EXT-X-DEFINE: QUERYPARAM %q has %d values in request URL %q, exactly one required", def.Name, len(values), requestURL)
			}
			vars[def.Name] = values[0]
		case DefineImport:
			if imported == nil {
				return nil, fmt.Errorf("EXT-X-DEFINE: IMPORT %q has no master playlist to import from", def.Name)
			}
			value, present := imported[def.Name]
			if !present {
				return nil, fmt.Errorf("EXT-X-DEFINE: IMPORT %q is not defined in the master playlist", def.Name)
			}
			vars[def.Name] = value
		default:
			vars[def.Name] = def.Value
		}
	}
	return vars, nil
}

// expandVariables replaces every {$name} reference in the URI template
// with the value of the variable declared in the playlist scope. The
// replacement is a single textual pass over the template: values are
// inserted verbatim, never re-scanned for further references and never
// percent-encoded. The tag argument identifies the location of the
// template for error reporting.
func expandVariables(tag, template string, vars map[string]string) (string, error) {
	if !strings.Contains(template, "{$") {
		return template, nil
	}
	unknown := ""
	expanded := reVariableRef.ReplaceAllStringFunc(template, func(ref string) string {
		name := ref[2 : len(ref)-1]
		value, ok := vars[name]
		if !ok {
			if unknown == "" {
				unknown = name
			}
			return ref
		}
		return value
	})
	if unknown != "" {
		return "", fmt.Errorf("%s: URI %q references undefined variable %q", tag, template, unknown)
	}
	return expanded, nil
}
