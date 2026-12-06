package preview

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"mime"
	"path/filepath"
	"strconv"
	"strings"

	gomail "gopkg.in/gomail.v2"
)

const assetPrefix = "asset:"

type resolvedAsset struct {
	path      string
	mediaType string
	data      []byte
}

// analysis holds the complete, tenant-scoped resource plan for one Preview.
// Catalog.Asset is called at most once for every path and the returned bytes
// are copied immediately so later mutations cannot affect either projection.
type analysis struct {
	tenant     string
	template   string
	catalog    Catalog
	assets     map[string]*resolvedAsset
	imageOrder []string
	imageIndex map[string]int
}

func newAnalysis(tenant, template string, catalog Catalog) *analysis {
	return &analysis{
		tenant:     tenant,
		template:   template,
		catalog:    catalog,
		assets:     make(map[string]*resolvedAsset),
		imageIndex: make(map[string]int),
	}
}

func (a *analysis) baseChain() []string {
	return []string{fmt.Sprintf("template %q", a.template)}
}

func (a *analysis) errf(chain []string, format string, args ...interface{}) error {
	return fmt.Errorf("preview: tenant %q: %s: %s", a.tenant,
		strings.Join(chain, " -> "), fmt.Sprintf(format, args...))
}

func appendChain(chain []string, value string) []string {
	out := make([]string, len(chain)+1)
	copy(out, chain)
	out[len(chain)] = value
	return out
}

func validateAssetPath(path string) error {
	if path == "" {
		return errors.New("empty path")
	}
	if strings.HasPrefix(path, "/") {
		return errors.New("absolute path")
	}
	if strings.ContainsRune(path, '\x00') {
		return errors.New("path contains NUL")
	}
	for _, segment := range strings.Split(path, "/") {
		switch segment {
		case "":
			return errors.New("empty path segment")
		case ".", "..":
			return fmt.Errorf("illegal path segment %q", segment)
		}
	}
	return nil
}

func normalizeMediaType(value string) (string, error) {
	if value == "" {
		return "", errors.New("empty media type")
	}
	mediaType, _, err := mime.ParseMediaType(value)
	if err != nil {
		return "", err
	}
	return mediaType, nil
}

func isImageMediaType(mediaType string) bool {
	lower := strings.ToLower(mediaType)
	if !strings.HasPrefix(lower, "image/") {
		return false
	}
	subtype := strings.TrimPrefix(lower, "image/")
	return subtype != "" && subtype != "*"
}

// fetch resolves a path through the current tenant's catalog and snapshots the
// returned bytes. It never consults another tenant and never uses the network.
func (a *analysis) fetch(path string, chain []string) (*resolvedAsset, error) {
	if err := validateAssetPath(path); err != nil {
		return nil, a.errf(chain, "invalid asset path %q: %v", path, err)
	}
	if asset, ok := a.assets[path]; ok {
		return asset, nil
	}
	raw, err := a.catalog.Asset(a.tenant, path)
	if err != nil {
		return nil, a.errf(chain, "cannot read asset %q: %v", path, err)
	}
	asset := &resolvedAsset{path: path}
	if raw.MediaType != "" {
		mediaType, err := normalizeMediaType(raw.MediaType)
		if err != nil {
			return nil, a.errf(chain, "asset %q has an invalid media type %q: %v", path, raw.MediaType, err)
		}
		asset.mediaType = mediaType
	}
	asset.data = append([]byte(nil), raw.Data...)
	a.assets[path] = asset
	return asset, nil
}

func (a *analysis) addImage(path string, chain []string) error {
	refChain := appendChain(chain, fmt.Sprintf("asset %q", path))
	asset, err := a.fetch(path, refChain)
	if err != nil {
		return err
	}
	if !isImageMediaType(asset.mediaType) {
		return a.errf(refChain, "asset %q has media type %q, want image/*", path, asset.mediaType)
	}
	if _, ok := a.imageIndex[path]; !ok {
		a.imageIndex[path] = len(a.imageOrder)
		a.imageOrder = append(a.imageOrder, path)
	}
	return nil
}

func (a *analysis) expandStylesheet(path string, chain []string, styleChain []string) (string, error) {
	for _, seen := range styleChain {
		if seen == path {
			return "", a.errf(chain, "stylesheet cycle at %q", path)
		}
	}
	asset, err := a.fetch(path, chain)
	if err != nil {
		return "", err
	}
	if asset.mediaType != "text/css" {
		return "", a.errf(chain, "asset %q has media type %q, want text/css", path, asset.mediaType)
	}
	return a.expandCSS(string(asset.data), chain, appendChain(styleChain, path))
}

// expandCSS expands asset: references in CSS order. Imported stylesheets are
// expanded in place, which preserves the order in which imports appear. A
// stylesheet repeated on the current recursion chain is a cycle; the same
// stylesheet imported from two independent chains is legal.
func (a *analysis) expandCSS(css string, chain []string, styleChain []string) (string, error) {
	var out strings.Builder
	for i := 0; i < len(css); {
		if strings.HasPrefix(css[i:], "/*") {
			end := strings.Index(css[i+2:], "*/")
			if end < 0 {
				out.WriteString(css[i:])
				break
			}
			end = i + 2 + end + 2
			out.WriteString(css[i:end])
			i = end
			continue
		}
		if strings.HasPrefix(css[i:], "<!--") {
			end := strings.Index(css[i+4:], "-->")
			if end < 0 {
				out.WriteString(css[i:])
				break
			}
			end = i + 4 + end + 3
			out.WriteString(css[i:end])
			i = end
			continue
		}
		c := css[i]
		if c == '"' || c == '\'' {
			// A CSS string that is not part of a url()/import is ordinary
			// text: similar-looking asset references inside it are not links.
			end := scanCSSString(css, i)
			out.WriteString(css[i:end])
			i = end
			continue
		}
		if atImportBoundary(css, i) {
			next, expanded, ok, err := a.importAt(css, i, chain, styleChain)
			if err != nil {
				return "", err
			}
			if ok {
				out.WriteString(expanded)
				i = next
				continue
			}
		}
		if urlStart(css, i) {
			next, wrote, err := a.urlAt(css, i, chain)
			if err != nil {
				return "", err
			}
			if next > i {
				out.WriteString(wrote)
				i = next
				continue
			}
		}
		out.WriteByte(c)
		i++
	}
	return out.String(), nil
}

func atImportBoundary(css string, i int) bool {
	const at = "@import"
	if i+len(at) > len(css) || !strings.EqualFold(css[i:i+len(at)], at) {
		return false
	}
	if i > 0 && isCSSIdentByte(css[i-1]) {
		return false
	}
	j := i + len(at)
	if j < len(css) && isCSSIdentByte(css[j]) {
		return false
	}
	return true
}

func (a *analysis) importAt(css string, i int, chain []string, styleChain []string) (int, string, bool, error) {
	j := skipCSSSpace(css, i+len("@import"))
	if j >= len(css) || css[j] != '"' {
		return i, "", false, nil
	}
	quoteEnd := strings.IndexByte(css[j+1:], '"')
	if quoteEnd < 0 {
		return i, "", false, nil
	}
	innerStart := j + 1
	innerEnd := innerStart + quoteEnd
	value := decodeCSSEscapes(css[innerStart:innerEnd])
	k := skipCSSSpace(css, innerEnd+1)
	if k >= len(css) || css[k] != ';' {
		return i, "", false, nil
	}
	end := k + 1
	if !strings.HasPrefix(value, assetPrefix) {
		// Non-asset imports are left untouched and never fetched.
		return end, css[i:end], true, nil
	}
	path := strings.TrimPrefix(value, assetPrefix)
	refChain := appendChain(chain, fmt.Sprintf("asset %q", path))
	expanded, err := a.expandStylesheet(path, refChain, styleChain)
	if err != nil {
		return 0, "", false, err
	}
	return end, expanded, true, nil
}

func urlStart(css string, i int) bool {
	const fn = "url"
	if i+len(fn) > len(css) || !strings.EqualFold(css[i:i+len(fn)], fn) {
		return false
	}
	if i > 0 && isCSSIdentByte(css[i-1]) {
		return false
	}
	j := skipCSSSpace(css, i+len(fn))
	return j < len(css) && css[j] == '('
}

func (a *analysis) urlAt(css string, i int, chain []string) (int, string, error) {
	j := skipCSSSpace(css, i+len("url"))
	if j >= len(css) || css[j] != '(' {
		return i, "", nil
	}
	k := skipCSSSpace(css, j+1)
	quoteLen := 0
	if k < len(css) {
		if css[k] == '"' {
			quoteLen = 1
		} else if strings.HasPrefix(css[k:], "&quot;") {
			quoteLen = len("&quot;")
		}
	}
	if quoteLen == 0 {
		// Only double-quoted CSS references are supported.
		return i, "", nil
	}
	innerStart := k + quoteLen
	var innerEnd, after int
	if quoteLen == 1 {
		e := strings.IndexByte(css[innerStart:], '"')
		if e < 0 {
			return i, "", nil
		}
		innerEnd = innerStart + e
		after = innerEnd + 1
	} else {
		e := strings.Index(css[innerStart:], "&quot;")
		if e < 0 {
			return i, "", nil
		}
		innerEnd = innerStart + e
		after = innerEnd + len("&quot;")
	}
	paren := skipCSSSpace(css, after)
	if paren >= len(css) || css[paren] != ')' {
		return i, "", nil
	}
	end := paren + 1
	value := decodeCSSEscapes(css[innerStart:innerEnd])
	if !strings.HasPrefix(value, assetPrefix) {
		return end, css[i:end], nil
	}
	path := strings.TrimPrefix(value, assetPrefix)
	if err := a.addImage(path, chain); err != nil {
		return 0, "", err
	}
	sentinel := imageSentinel(a.imageIndex[path])
	return end, css[i:innerStart] + sentinel + css[innerEnd:end], nil
}

func isCSSIdentByte(c byte) bool {
	return c == '_' || c == '-' || c >= '0' && c <= '9' ||
		c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= 0x80
}

func skipCSSSpace(css string, i int) int {
	for i < len(css) {
		switch css[i] {
		case ' ', '\t', '\r', '\n', '\f':
			i++
		default:
			return i
		}
	}
	return i
}

func scanCSSString(css string, i int) int {
	quote := css[i]
	for j := i + 1; j < len(css); j++ {
		if css[j] == '\\' {
			j++
			continue
		}
		if css[j] == quote {
			return j + 1
		}
	}
	return len(css)
}

// decodeCSSEscapes decodes CSS escapes such as the \2f (/) that
// html/template emits for URLs inside style elements. Other escapes are left
// untouched.
func decodeCSSEscapes(value string) string {
	if !strings.ContainsRune(value, '\\') {
		return value
	}
	var out strings.Builder
	for i := 0; i < len(value); i++ {
		c := value[i]
		if c != '\\' || i+1 >= len(value) {
			out.WriteByte(c)
			continue
		}
		j := i + 1
		if !isHexByte(value[j]) {
			out.WriteByte(value[j])
			i = j
			continue
		}
		n := 0
		for j < len(value) && n < 6 && isHexByte(value[j]) {
			j++
			n++
		}
		if j < len(value) && (value[j] == ' ' || value[j] == '\t' || value[j] == '\r' || value[j] == '\n') {
			j++
		}
		code, err := strconv.ParseInt(value[i+1:i+1+n], 16, 32)
		if err != nil || code <= 0 || code > 0x10FFFF {
			out.WriteString(value[i:j])
		} else {
			out.WriteRune(rune(code))
		}
		i = j - 1
	}
	return out.String()
}

func isHexByte(c byte) bool {
	return c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F'
}

func imageSentinel(index int) string {
	return "\x00A" + strconv.Itoa(index) + "\x00"
}

// processDocument walks rendered HTML, ignoring comments and raw text
// elements. It recognizes img src, element style, style elements and
// stylesheet links, and replaces asset: URLs with image sentinels or expanded
// CSS. The returned document is the shared intermediate for both projections.
func (a *analysis) processDocument(doc string, chain []string) (string, error) {
	var out strings.Builder
	for i := 0; i < len(doc); {
		next := strings.IndexByte(doc[i:], '<')
		if next < 0 {
			out.WriteString(doc[i:])
			break
		}
		if next > 0 {
			out.WriteString(doc[i : i+next])
			i += next
		}
		if strings.HasPrefix(doc[i:], "<!--") {
			end := strings.Index(doc[i+4:], "-->")
			if end < 0 {
				out.WriteString(doc[i:])
				break
			}
			end = i + 4 + end + 3
			out.WriteString(doc[i:end])
			i = end
			continue
		}
		if strings.HasPrefix(doc[i:], "<!") || strings.HasPrefix(doc[i:], "<?") {
			end := strings.IndexByte(doc[i:], '>')
			if end < 0 {
				out.WriteString(doc[i:])
				break
			}
			end = i + end + 1
			out.WriteString(doc[i:end])
			i = end
			continue
		}
		if i+1 < len(doc) && doc[i+1] == '/' {
			end := strings.IndexByte(doc[i:], '>')
			if end < 0 {
				out.WriteString(doc[i:])
				break
			}
			end = i + end + 1
			out.WriteString(doc[i:end])
			i = end
			continue
		}
		if i+1 >= len(doc) || !isTagNameStart(doc[i+1]) {
			out.WriteByte('<')
			i++
			continue
		}
		start := i
		end := findHTMLTagEnd(doc, start)
		tag := doc[start:end]
		name, attrs := parseHTMLStartTag(tag)
		lower := strings.ToLower(name)
		switch lower {
		case "style":
			closeStart, closeEnd := findHTMLRawClose(doc, end, "style")
			contentEnd := len(doc)
			if closeStart >= 0 {
				contentEnd = closeStart
			}
			css, err := a.expandCSS(doc[end:contentEnd], chain, nil)
			if err != nil {
				return "", err
			}
			out.WriteString(tag)
			out.WriteString(css)
			if closeStart >= 0 {
				out.WriteString(doc[closeStart:closeEnd])
			}
			i = contentEnd
			if closeStart >= 0 {
				i = closeEnd
			}
			continue
		case "script", "textarea", "title", "xmp", "iframe", "noembed", "noframes", "plaintext":
			out.WriteString(tag)
			closeStart, closeEnd := findHTMLRawClose(doc, end, lower)
			if closeStart < 0 {
				out.WriteString(doc[end:])
				i = len(doc)
			} else {
				out.WriteString(doc[end:closeEnd])
				i = closeEnd
			}
			continue
		case "link":
			replacement, replaced, err := a.processLink(tag, attrs, chain)
			if err != nil {
				return "", err
			}
			if replaced {
				out.WriteString(replacement)
			} else {
				newTag, err := a.processTagAttrs(tag, attrs, lower, chain)
				if err != nil {
					return "", err
				}
				out.WriteString(newTag)
			}
			i = end
			continue
		default:
			newTag, err := a.processTagAttrs(tag, attrs, lower, chain)
			if err != nil {
				return "", err
			}
			out.WriteString(newTag)
			i = end
			continue
		}
	}
	return out.String(), nil
}

func (a *analysis) processLink(tag string, attrs []htmlAttr, chain []string) (string, bool, error) {
	stylesheet := false
	href := ""
	hrefQuoted := false
	for _, attr := range attrs {
		if !attr.hasValue || attr.quote != '"' {
			continue
		}
		switch strings.ToLower(attr.name) {
		case "rel":
			for _, token := range strings.Fields(tag[attr.valStart:attr.valEnd]) {
				if strings.EqualFold(token, "stylesheet") {
					stylesheet = true
				}
			}
		case "href":
			href = tag[attr.valStart:attr.valEnd]
			hrefQuoted = true
		}
	}
	if !stylesheet || !hrefQuoted || !strings.HasPrefix(href, assetPrefix) {
		return "", false, nil
	}
	path := strings.TrimPrefix(href, assetPrefix)
	refChain := appendChain(chain, fmt.Sprintf("asset %q", path))
	css, err := a.expandStylesheet(path, refChain, nil)
	if err != nil {
		return "", false, err
	}
	return "<style>" + css + "</style>", true, nil
}

func (a *analysis) processTagAttrs(tag string, attrs []htmlAttr, tagName string, chain []string) (string, error) {
	type edit struct {
		start, end int
		text       string
	}
	var edits []edit
	for _, attr := range attrs {
		if !attr.hasValue || attr.quote != '"' {
			continue
		}
		value := tag[attr.valStart:attr.valEnd]
		switch {
		case strings.EqualFold(attr.name, "style"):
			css, err := a.expandCSS(value, chain, nil)
			if err != nil {
				return "", err
			}
			if css != value {
				edits = append(edits, edit{attr.valStart, attr.valEnd, css})
			}
		case tagName == "img" && strings.EqualFold(attr.name, "src") && strings.HasPrefix(value, assetPrefix):
			path := strings.TrimPrefix(value, assetPrefix)
			if err := a.addImage(path, chain); err != nil {
				return "", err
			}
			edits = append(edits, edit{attr.valStart, attr.valEnd, imageSentinel(a.imageIndex[path])})
		}
	}
	if len(edits) == 0 {
		return tag, nil
	}
	var out strings.Builder
	last := 0
	for _, e := range edits {
		if e.start < last {
			continue
		}
		out.WriteString(tag[last:e.start])
		out.WriteString(e.text)
		last = e.end
	}
	out.WriteString(tag[last:])
	return out.String(), nil
}

type htmlAttr struct {
	name     string
	valStart int
	valEnd   int
	quote    byte
	hasValue bool
}

func parseHTMLStartTag(tag string) (string, []htmlAttr) {
	i := 1
	if i < len(tag) && tag[i] == '/' {
		i++
	}
	nameStart := i
	for i < len(tag) && !isHTMLSpace(tag[i]) && tag[i] != '/' && tag[i] != '>' {
		i++
	}
	name := tag[nameStart:i]
	var attrs []htmlAttr
	for i < len(tag) {
		for i < len(tag) && isHTMLSpace(tag[i]) {
			i++
		}
		if i >= len(tag) || tag[i] == '>' {
			break
		}
		if tag[i] == '/' {
			i++
			continue
		}
		attrStart := i
		for i < len(tag) && !isHTMLSpace(tag[i]) && tag[i] != '=' && tag[i] != '/' && tag[i] != '>' {
			i++
		}
		attr := htmlAttr{name: tag[attrStart:i]}
		for i < len(tag) && isHTMLSpace(tag[i]) {
			i++
		}
		if i < len(tag) && tag[i] == '=' {
			i++
			for i < len(tag) && isHTMLSpace(tag[i]) {
				i++
			}
			if i < len(tag) && (tag[i] == '"' || tag[i] == '\'') {
				quote := tag[i]
				i++
				valueStart := i
				for i < len(tag) && tag[i] != quote {
					i++
				}
				attr.valStart = valueStart
				attr.valEnd = i
				attr.quote = quote
				attr.hasValue = true
				if i < len(tag) {
					i++
				}
			} else {
				valueStart := i
				for i < len(tag) && !isHTMLSpace(tag[i]) && tag[i] != '>' {
					i++
				}
				attr.valStart = valueStart
				attr.valEnd = i
				attr.hasValue = true
			}
		}
		if attr.name != "" {
			attrs = append(attrs, attr)
		}
	}
	return name, attrs
}

func isHTMLSpace(c byte) bool {
	return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'
}

func isTagNameStart(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z'
}

func findHTMLTagEnd(s string, start int) int {
	var quote byte
	for i := start + 1; i < len(s); i++ {
		c := s[i]
		if quote != 0 {
			if c == quote {
				quote = 0
			}
			continue
		}
		switch c {
		case '"', '\'':
			quote = c
		case '>':
			return i + 1
		}
	}
	return len(s)
}

func findHTMLRawClose(s string, from int, name string) (int, int) {
	lower := strings.ToLower(s)
	for from < len(lower) {
		k := strings.Index(lower[from:], "</"+name)
		if k < 0 {
			return -1, -1
		}
		p := from + k
		q := p + 2 + len(name)
		if q >= len(s) {
			return -1, -1
		}
		if !isHTMLSpace(s[q]) && s[q] != '>' {
			from = q
			continue
		}
		e := strings.IndexByte(s[p:], '>')
		if e < 0 {
			return -1, -1
		}
		return p, p + e + 1
	}
	return -1, -1
}

func (a *analysis) project(doc string, browser bool) string {
	for index, path := range a.imageOrder {
		asset := a.assets[path]
		var replacement string
		if browser {
			replacement = "data:" + asset.mediaType + ";base64," +
				base64.StdEncoding.EncodeToString(asset.data)
		} else {
			replacement = "cid:" + cidFor(a.tenant, path)
		}
		doc = strings.ReplaceAll(doc, imageSentinel(index), replacement)
	}
	return doc
}

func cidFor(tenant, path string) string {
	sum := sha256.Sum256([]byte(tenant + "\x00" + path))
	return hex.EncodeToString(sum[:])[:32] + "@preview"
}

func (a *analysis) planAttachments(paths []string, chain []string) error {
	for _, path := range paths {
		refChain := appendChain(chain, fmt.Sprintf("asset %q", path))
		if _, err := a.fetch(path, refChain); err != nil {
			return err
		}
	}
	return nil
}

// buildEML writes the message with gomail's existing mixed/related/alternative
// hierarchy. Images become inline parts keyed by their CIDs and the declared
// attachments keep their order. Every part copies the snapshot bytes.
func (a *analysis) buildEML(text, emailHTML string, attachments []string) ([]byte, error) {
	m := gomail.NewMessage()
	m.SetBody("text/plain", text)
	m.AddAlternative("text/html", emailHTML)

	for _, path := range a.imageOrder {
		asset := a.assets[path]
		name := filepath.Base(path)
		contentID := cidFor(a.tenant, path)
		m.Embed(path,
			gomail.SetCopyFunc(dataCopier(asset.data)),
			gomail.SetHeader(map[string][]string{
				"Content-Type": {asset.mediaType + `; name="` + name + `"`},
				"Content-ID":   {"<" + contentID + ">"},
			}),
		)
	}

	for _, path := range attachments {
		asset := a.assets[path]
		name := filepath.Base(path)
		settings := []gomail.FileSetting{gomail.SetCopyFunc(dataCopier(asset.data))}
		if asset.mediaType != "" {
			settings = append(settings, gomail.SetHeader(map[string][]string{
				"Content-Type": {asset.mediaType + `; name="` + name + `"`},
			}))
		}
		m.Attach(path, settings...)
	}

	var out bytes.Buffer
	if _, err := m.WriteTo(&out); err != nil {
		return nil, a.errf(a.baseChain(), "cannot write EML: %v", err)
	}
	return out.Bytes(), nil
}

func dataCopier(data []byte) func(io.Writer) error {
	return func(w io.Writer) error {
		_, err := w.Write(data)
		return err
	}
}
