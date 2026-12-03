package preview

import (
	"html"
	"sort"
	"strings"
)

// htmlItem is a place in the rendered HTML that may reference tenant assets.
type htmlItem struct {
	kind       itemKind
	start, end int    // byte span replaced in the projection
	value      string // raw attribute value or style element body
	pathRaw    string // link href value, including the asset: prefix
}

type itemKind int

const (
	itemImgSrc itemKind = iota
	itemStyleAttr
	itemStyleElement
	itemStylesheetLink
)

// scanHTML finds asset references in rendered HTML. It only recognizes
// double-quoted attributes, the style attribute, style elements, and
// <link rel="stylesheet" href="asset:...">. Tags and attribute names are
// case-insensitive. Text content and comments are not interpreted, so words
// that merely look like references are ignored. Malformed markup is tolerated:
// it simply yields no item.
func scanHTML(src string) []htmlItem {
	var items []htmlItem
	for i := 0; i < len(src); {
		if src[i] != '<' {
			if j := strings.IndexByte(src[i:], '<'); j >= 0 {
				i += j
			} else {
				i = len(src)
			}
			continue
		}
		switch {
		case strings.HasPrefix(src[i:], "<!--"):
			if j := strings.Index(src[i+4:], "-->"); j >= 0 {
				i += 4 + j + 3
			} else {
				i = len(src)
			}
		case strings.HasPrefix(src[i:], "<!"), strings.HasPrefix(src[i:], "<?"):
			if j := strings.IndexByte(src[i:], '>'); j >= 0 {
				i += j + 1
			} else {
				i = len(src)
			}
		case strings.HasPrefix(src[i:], "</"):
			if j := strings.IndexByte(src[i:], '>'); j >= 0 {
				i += j + 1
			} else {
				i = len(src)
			}
		default:
			tag, ok := parseStartTag(src, i)
			if !ok {
				i++
				continue
			}
			if isRawTextTag(tag.name) {
				bodyStart, closeStart, ok := rawTextBody(src, tag.end, tag.name)
				if !ok {
					i = len(src)
					continue
				}
				if tag.name == "style" && bodyStart < closeStart {
					items = append(items, htmlItem{
						kind:  itemStyleElement,
						start: bodyStart,
						end:   closeStart,
						value: src[bodyStart:closeStart],
					})
				}
				if j := strings.IndexByte(src[closeStart:], '>'); j >= 0 {
					i = closeStart + j + 1
				} else {
					i = len(src)
				}
				continue
			}
			if href := stylesheetHref(tag); href != "" {
				items = append(items, htmlItem{
					kind:    itemStylesheetLink,
					start:   i,
					end:     tag.end,
					pathRaw: href,
				})
			} else {
				// Only img src is a supported image reference; src on other
				// elements is left untouched.
				if tag.name == "img" {
					if v, ok := tag.attr("src"); ok {
						items = append(items, htmlItem{kind: itemImgSrc, start: v.start, end: v.end, value: v.value})
					}
				}
				if v, ok := tag.attr("style"); ok {
					items = append(items, htmlItem{kind: itemStyleAttr, start: v.start, end: v.end, value: v.value})
				}
			}
			i = tag.end
		}
	}
	return items
}

type htmlTag struct {
	name      string
	end       int // offset just past '>'
	attrs     []htmlAttr
	selfClose bool
}

type htmlAttr struct {
	name       string
	start, end int // span of the double-quoted value, excluding quotes
	value      string
	quoted     bool
}

func (t htmlTag) attr(name string) (htmlAttr, bool) {
	for _, a := range t.attrs {
		if a.name == name && a.quoted {
			return a, true
		}
	}
	return htmlAttr{}, false
}

// stylesheetHref returns the href value when the tag is a stylesheet link with
// an asset reference, and "" otherwise. Attributes are matched by name in any
// order.
func stylesheetHref(tag htmlTag) string {
	var href string
	linkOK := false
	relOK := false
	for _, a := range tag.attrs {
		if !a.quoted {
			continue
		}
		switch a.name {
		case "href":
			href, linkOK = a.value, isAssetRef(a.value)
		case "rel":
			for _, tok := range strings.Fields(strings.ToLower(a.value)) {
				if tok == "stylesheet" {
					relOK = true
				}
			}
		}
	}
	if !linkOK || !relOK {
		return ""
	}
	return href
}

func isRawTextTag(name string) bool {
	switch name {
	case "style", "script", "textarea", "title":
		return true
	}
	return false
}

// rawTextBody returns the content span and the offset of the closing tag that
// ends a raw text element.
func rawTextBody(src string, from int, name string) (bodyStart, closeStart int, ok bool) {
	closing := "</" + name
	for j := from; j < len(src); j++ {
		if src[j] == '<' && strings.HasPrefix(strings.ToLower(src[j:]), closing) {
			return from, j, true
		}
	}
	return 0, 0, false
}

// parseStartTag parses the start tag beginning at i. Only a well-formed subset
// is accepted; anything else is left untouched.
func parseStartTag(src string, i int) (htmlTag, bool) {
	j := i + 1
	if j >= len(src) || !isTagNameByte(src[j]) {
		return htmlTag{}, false
	}
	start := j
	for j < len(src) && isTagNameByte(src[j]) {
		j++
	}
	tag := htmlTag{name: strings.ToLower(src[start:j])}
	for j < len(src) {
		for j < len(src) && isHTMLSpace(src[j]) {
			j++
		}
		if j >= len(src) {
			return htmlTag{}, false
		}
		if src[j] == '>' {
			tag.end = j + 1
			return tag, true
		}
		if src[j] == '/' {
			tag.selfClose = true
			j++
			continue
		}
		// Attribute name.
		nameStart := j
		for j < len(src) && !isHTMLSpace(src[j]) && src[j] != '=' && src[j] != '>' && src[j] != '/' {
			j++
		}
		if j == nameStart {
			j++
			continue
		}
		attr := htmlAttr{name: strings.ToLower(src[nameStart:j])}
		for j < len(src) && isHTMLSpace(src[j]) {
			j++
		}
		if j < len(src) && src[j] == '=' {
			j++
			for j < len(src) && isHTMLSpace(src[j]) {
				j++
			}
			if j < len(src) && src[j] == '"' {
				valueStart := j + 1
				j = valueStart
				for j < len(src) && src[j] != '"' {
					j++
				}
				if j >= len(src) {
					return htmlTag{}, false
				}
				attr.start, attr.end = valueStart, j
				attr.value = src[valueStart:j]
				attr.quoted = true
				j++
			} else {
				for j < len(src) && !isHTMLSpace(src[j]) && src[j] != '>' && src[j] != '/' {
					j++
				}
			}
		}
		tag.attrs = append(tag.attrs, attr)
	}
	return htmlTag{}, false
}

func isTagNameByte(b byte) bool {
	return b >= 'a' && b <= 'z' || b >= 'A' && b <= 'Z' || b >= '0' && b <= '9' || b == '-' || b == '_' || b == ':'
}

func isHTMLSpace(b byte) bool {
	return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\f'
}

// replacement replaces [start,end) in a source string.
type replacement struct {
	start, end int
	text       string
}

// applyReplacements rewrites src given replacement spans. Spans are sorted by
// start; overlapping or out-of-range spans are ignored.
func applyReplacements(src string, repls []replacement) string {
	sort.Slice(repls, func(i, j int) bool { return repls[i].start < repls[j].start })
	var b strings.Builder
	last := 0
	for _, r := range repls {
		if r.start < last || r.end > len(src) {
			continue
		}
		b.WriteString(src[last:r.start])
		b.WriteString(r.text)
		last = r.end
	}
	b.WriteString(src[last:])
	return b.String()
}

// htmlUnescape decodes HTML entities in an attribute value or style body.
func htmlUnescape(s string) string { return html.UnescapeString(s) }

// htmlEscapeAttr escapes a rewritten CSS body for a double-quoted style
// attribute. Double quotes use the named &quot; entity, as html/template does,
// while ampersands and angle brackets are escaped too.
func htmlEscapeAttr(s string) string {
	s = strings.ReplaceAll(s, `&`, "&amp;")
	s = strings.ReplaceAll(s, `"`, "&quot;")
	s = strings.ReplaceAll(s, `<`, "&lt;")
	s = strings.ReplaceAll(s, `>`, "&gt;")
	return s
}
