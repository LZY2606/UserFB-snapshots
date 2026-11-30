package m3u8

/*
 Part of M3U8 parser & generator library.
 This file implements EXT-X-DEFINE variable scopes and variable
 substitution for URI references (RFC 8210).

 ॐ तारे तुत्तारे तुरे स्व
*/

import (
	"bytes"
	"fmt"
	"net/url"
	"regexp"
	"strings"
)

const definePrefix = "#EXT-X-DEFINE:"

// reVariable matches HLS variable references of the form {$NAME}.
// Replacement happens in a single pass: text inserted by a replacement
// is never scanned again, so values containing variable references are
// not expanded recursively.
var reVariable = regexp.MustCompile(`\{\$([A-Za-z0-9_-]+)\}`)

// uriTemplate stores the raw URI when it contains a variable reference.
// Plain URIs keep an empty template: playlists without variables keep
// their original read/write behaviour.
func uriTemplate(raw string) string {
	if strings.Contains(raw, "{") {
		return raw
	}
	return ""
}

// outputURI returns the URI to write into an encoded playlist. A stored
// raw template always wins, so an Encode/Decode round trip preserves
// {$NAME} references instead of emitting a partially expanded URI.
// Plain playlists (no template) behave exactly as before.
func outputURI(uri, template string) string {
	if template != "" {
		return template
	}
	return uri
}

// parseDefine parses one EXT-X-DEFINE attribute list into a Define.
func parseDefine(line string) *Define {
	d := new(Define)
	for k, v := range decodeParamsLine(strings.TrimPrefix(line, definePrefix)) {
		switch k {
		case "NAME":
			d.Name = v
		case "VALUE":
			d.Value = v
		case "QUERYPARAM":
			d.QueryParam = v
		case "IMPORT":
			d.Import = v
		}
	}
	return d
}

func newScope() *Scope {
	return &Scope{resolved: make(map[string]string)}
}

// addIssue records a substitution problem at a concrete tag location.
func (s *Scope) addIssue(tag string, segment int, variable, message string) {
	s.issues = append(s.issues, &VariableIssue{
		Tag:      tag,
		Segment:  segment,
		Variable: variable,
		Message:  message,
	})
}

// Issues returns all problems found while building the scope and
// expanding its URI references. The raw playlist model and any URIs
// resolved before the failure stay usable.
func (s *Scope) Issues() []*VariableIssue {
	if s == nil {
		return nil
	}
	return s.issues
}

// ResolvedValue returns the value resolved for a declared variable.
func (s *Scope) ResolvedValue(name string) (string, bool) {
	if s == nil || s.resolved == nil {
		return "", false
	}
	v, ok := s.resolved[name]
	return v, ok
}

// build resolves the declared variables once for a request. imported
// carries the variables an explicit EXT-X-DEFINE IMPORT may draw from;
// nothing else is inherited.
func (s *Scope) build(requestURL string, imported map[string]string) {
	s.resolved = make(map[string]string)
	s.issues = nil

	var query url.Values
	if requestURL != "" {
		if u, err := url.Parse(requestURL); err == nil {
			query = u.Query()
		}
	}

	declared := make(map[string]bool)
	for _, d := range s.Defines {
		switch {
		case d.Name != "":
			if declared[d.Name] {
				s.addIssue("EXT-X-DEFINE", 0, d.Name, fmt.Sprintf("duplicate variable declaration %q", d.Name))
				continue
			}
			declared[d.Name] = true
			s.resolved[d.Name] = d.Value
		case d.QueryParam != "":
			if declared[d.QueryParam] {
				s.addIssue("EXT-X-DEFINE", 0, d.QueryParam, fmt.Sprintf("duplicate variable declaration %q", d.QueryParam))
				continue
			}
			declared[d.QueryParam] = true
			values, ok := query[d.QueryParam]
			switch {
			case query == nil || !ok:
				s.addIssue("EXT-X-DEFINE", 0, d.QueryParam, fmt.Sprintf("QUERYPARAM %q is absent from the request URL", d.QueryParam))
			case len(values) > 1:
				s.addIssue("EXT-X-DEFINE", 0, d.QueryParam, fmt.Sprintf("QUERYPARAM %q has %d values, exactly one is required", d.QueryParam, len(values)))
			case values[0] == "":
				s.addIssue("EXT-X-DEFINE", 0, d.QueryParam, fmt.Sprintf("QUERYPARAM %q has an empty value", d.QueryParam))
			default:
				s.resolved[d.QueryParam] = values[0]
			}
		case d.Import != "":
			if declared[d.Import] {
				s.addIssue("EXT-X-DEFINE", 0, d.Import, fmt.Sprintf("duplicate variable declaration %q", d.Import))
				continue
			}
			declared[d.Import] = true
			value, ok := imported[d.Import]
			if !ok {
				s.addIssue("EXT-X-DEFINE", 0, d.Import, fmt.Sprintf("IMPORT %q is not defined by the imported playlist", d.Import))
				continue
			}
			s.resolved[d.Import] = value
		default:
			s.addIssue("EXT-X-DEFINE", 0, "", "malformed tag: expected NAME/VALUE, QUERYPARAM or IMPORT")
		}
	}
}

// expand performs one textual substitution pass over template. It
// returns the expanded text and the first unknown variable reference,
// if any. On failure the caller keeps the previously computed URI.
func (s *Scope) expand(template string) (string, *VariableIssue) {
	var issue *VariableIssue
	expanded := reVariable.ReplaceAllStringFunc(template, func(ref string) string {
		name := reVariable.FindStringSubmatch(ref)[1]
		value, ok := s.resolved[name]
		if !ok {
			if issue == nil {
				issue = &VariableIssue{Variable: name, Message: fmt.Sprintf("unknown variable %q", name)}
			}
			return ref
		}
		return value
	})
	if issue != nil {
		return template, issue
	}
	return expanded, nil
}

// apply expands template and, when base is non-nil, resolves the
// relative reference against it. Substitution precedes URL parsing so
// braces never get percent-encoded and already encoded paths keep their
// encoding.
func (s *Scope) apply(template string, base *url.URL) (string, *VariableIssue) {
	expanded, issue := s.expand(template)
	if issue != nil {
		return template, issue
	}
	if base == nil {
		return expanded, nil
	}
	ref, err := url.Parse(expanded)
	if err != nil {
		return expanded, nil
	}
	return base.ResolveReference(ref).String(), nil
}

// ResolveVariables builds the master playlist variable scope from its
// EXT-X-DEFINE tags and requestURL query parameters, then expands the
// variant, I-frame and alternative media URIs. Names, titles and other
// tag attributes are never substituted. The returned issues (also kept
// on Scope) locate every failed declaration or reference.
func (p *MasterPlaylist) ResolveVariables(requestURL string) ([]*VariableIssue, error) {
	if p.Scope == nil {
		p.Scope = newScope()
	}
	p.Scope.build(requestURL, nil)

	base := parseBaseURL(requestURL)
	for _, variant := range p.Variants {
		if variant.URITpl == "" {
			continue
		}
		tag := "EXT-X-STREAM-INF"
		if variant.Iframe {
			tag = "EXT-X-I-FRAME-STREAM-INF"
		}
		uri, issue := p.Scope.apply(variant.URITpl, base)
		if issue != nil {
			issue.Tag = tag
			p.Scope.issues = append(p.Scope.issues, issue)
			continue
		}
		variant.URI = uri
	}
	for _, variant := range p.Variants {
		for _, alt := range variant.Alternatives {
			if alt.URITpl == "" {
				continue
			}
			uri, issue := p.Scope.apply(alt.URITpl, base)
			if issue != nil {
				issue.Tag = "EXT-X-MEDIA"
				p.Scope.issues = append(p.Scope.issues, issue)
				continue
			}
			alt.URI = uri
		}
	}
	p.ResetCache()
	return p.Scope.issues, issuesError(p.Scope.issues)
}

// ResolveVariables builds the media playlist variable scope. Variables
// are taken from the playlist own EXT-X-DEFINE tags, the requestURL
// query parameters and the variables it explicitly IMPORTs from the
// already resolved master playlist; the full master table is never
// inherited. Segment, EXT-X-MAP and EXT-X-KEY URIs are expanded.
func (p *MediaPlaylist) ResolveVariables(requestURL string, master *MasterPlaylist) ([]*VariableIssue, error) {
	if p.Scope == nil {
		p.Scope = newScope()
	}
	var imported map[string]string
	if master != nil && master.Scope != nil && master.Scope.resolved != nil {
		imported = master.Scope.resolved
	}
	p.Scope.build(requestURL, imported)

	base := parseBaseURL(requestURL)
	if p.Key != nil && p.Key.URITpl != "" {
		uri, issue := p.Scope.apply(p.Key.URITpl, base)
		if issue != nil {
			issue.Tag = "EXT-X-KEY"
			p.Scope.issues = append(p.Scope.issues, issue)
		} else {
			p.Key.URI = uri
		}
	}
	if p.Map != nil && p.Map.URITpl != "" {
		uri, issue := p.Scope.apply(p.Map.URITpl, base)
		if issue != nil {
			issue.Tag = "EXT-X-MAP"
			p.Scope.issues = append(p.Scope.issues, issue)
		} else {
			p.Map.URI = uri
		}
	}
	for n, seg := range p.GetAllSegments() {
		position := n + 1
		if seg.Key != nil && seg.Key != p.Key && seg.Key.URITpl != "" {
			uri, issue := p.Scope.apply(seg.Key.URITpl, base)
			if issue != nil {
				issue.Tag = "EXT-X-KEY"
				issue.Segment = position
				p.Scope.issues = append(p.Scope.issues, issue)
			} else {
				seg.Key.URI = uri
			}
		}
		if seg.Map != nil && seg.Map != p.Map && seg.Map.URITpl != "" {
			uri, issue := p.Scope.apply(seg.Map.URITpl, base)
			if issue != nil {
				issue.Tag = "EXT-X-MAP"
				issue.Segment = position
				p.Scope.issues = append(p.Scope.issues, issue)
			} else {
				seg.Map.URI = uri
			}
		}
		if seg.URITpl == "" {
			continue
		}
		uri, issue := p.Scope.apply(seg.URITpl, base)
		if issue != nil {
			issue.Tag = "EXTINF"
			issue.Segment = position
			p.Scope.issues = append(p.Scope.issues, issue)
			continue
		}
		seg.URI = uri
	}
	p.ResetCache()
	return p.Scope.issues, issuesError(p.Scope.issues)
}

func parseBaseURL(requestURL string) *url.URL {
	if requestURL == "" {
		return nil
	}
	base, err := url.Parse(requestURL)
	if err != nil {
		return nil
	}
	return base
}

func issuesError(issues []*VariableIssue) error {
	if len(issues) == 0 {
		return nil
	}
	messages := make([]string, 0, len(issues))
	for _, issue := range issues {
		messages = append(messages, issue.Error())
	}
	return fmt.Errorf("variable substitution failed:\n%s", strings.Join(messages, "\n"))
}

// encodeDefines writes the raw EXT-X-DEFINE declarations, preserving
// NAME/VALUE, QUERYPARAM and IMPORT forms.
func encodeDefines(buf *bytes.Buffer, defines []*Define) {
	for _, d := range defines {
		switch {
		case d.Name != "":
			buf.WriteString(definePrefix)
			buf.WriteString("NAME=\"")
			buf.WriteString(d.Name)
			buf.WriteString("\",VALUE=\"")
			buf.WriteString(d.Value)
			buf.WriteString("\"\n")
		case d.QueryParam != "":
			buf.WriteString(definePrefix)
			buf.WriteString("QUERYPARAM=")
			buf.WriteString(d.QueryParam)
			buf.WriteRune('\n')
		case d.Import != "":
			buf.WriteString(definePrefix)
			buf.WriteString("IMPORT=\"")
			buf.WriteString(d.Import)
			buf.WriteString("\"\n")
		}
	}
}
