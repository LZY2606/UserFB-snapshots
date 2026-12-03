package preview

import (
	"strings"
)

// cssImport is an @import statement found in a stylesheet. start and end are
// byte offsets of the whole statement including its terminating semicolon.
// ref is the referenced value exactly as written, including the asset: prefix.
type cssImport struct {
	ref        string
	start, end int
}

// cssURL is a url("asset:...") reference found in a stylesheet. raw is the
// reference exactly as written between the quotes.
type cssURL struct {
	raw        string
	start, end int
}

// scanCSS finds @import "asset:..." statements and url("asset:...") references
// outside CSS comments and strings. Only the restricted statement forms we
// support are recognized; every other occurrence is left untouched.
func scanCSS(src string) (imports []cssImport, refs []cssURL) {
	for i := 0; i < len(src); {
		switch {
		case strings.HasPrefix(src[i:], "/*"):
			if j := strings.Index(src[i+2:], "*/"); j >= 0 {
				i += 2 + j + 2
			} else {
				i = len(src)
			}
		case src[i] == '"' || src[i] == '\'':
			i = skipCSSString(src, i)
		case src[i] == '@':
			if ref, end, ok := atImport(src, i); ok {
				imports = append(imports, cssImport{ref: ref, start: i, end: end})
				i = end
			} else {
				i++
			}
		case (src[i] == 'u' || src[i] == 'U') && isURLCall(src, i):
			if raw, end, ok := parseURLCall(src, i); ok {
				refs = append(refs, cssURL{raw: raw, start: i, end: end})
				i = end
			} else {
				i++
			}
		default:
			i++
		}
	}
	return imports, refs
}

// skipCSSString returns the offset just past the string literal at i.
func skipCSSString(src string, i int) int {
	quote := src[i]
	for i++; i < len(src); i++ {
		switch src[i] {
		case '\\':
			i++
		case quote:
			return i + 1
		}
	}
	return len(src)
}

// atImport parses `@import "asset:...";` starting at i and returns the
// referenced value and the offset just past the semicolon. It reports false
// when the text at i is not that exact form.
func atImport(src string, i int) (string, int, bool) {
	const keyword = "@import"
	rest := i + len(keyword)
	if !strings.HasPrefix(src[i:], keyword) || rest >= len(src) || !isCSSSpace(src[rest]) {
		return "", i, false
	}
	j := skipCSSSpace(src, rest)
	if j >= len(src) || !strings.HasPrefix(src[j:], `"`+assetRefPrefix) {
		return "", i, false
	}
	close := skipCSSString(src, j)
	if close > len(src) || src[close-1] != '"' {
		return "", i, false
	}
	k := skipCSSSpace(src, close)
	if k >= len(src) || src[k] != ';' {
		return "", i, false
	}
	return src[j+1 : close-1], k + 1, true
}

// isURLCall reports whether a url( function starts at i. A CSS identifier
// character immediately before i means this is part of a longer name (for
// example "myurl(") and is not a function call.
func isURLCall(src string, i int) bool {
	if i > 0 && isCSSIdentChar(src[i-1]) {
		return false
	}
	if !strings.HasPrefix(strings.ToLower(src[i:]), "url") {
		return false
	}
	if i+3 == len(src) {
		return true
	}
	return isCSSSpace(src[i+3]) || src[i+3] == '('
}

func isCSSIdentChar(b byte) bool {
	return b >= 'a' && b <= 'z' || b >= 'A' && b <= 'Z' || b >= '0' && b <= '9' ||
		b == '-' || b == '_' || b >= 0x80
}

// parseURLCall parses `url("asset:...")` starting at i. It returns the value as
// written and the offset just past the closing parenthesis.
func parseURLCall(src string, i int) (string, int, bool) {
	j := skipCSSSpace(src, i+3)
	if j >= len(src) || src[j] != '(' {
		return "", i, false
	}
	j = skipCSSSpace(src, j+1)
	if j >= len(src) || !strings.HasPrefix(src[j:], `"`+assetRefPrefix) {
		return "", i, false
	}
	close := skipCSSString(src, j)
	if close > len(src) || src[close-1] != '"' {
		return "", i, false
	}
	k := skipCSSSpace(src, close)
	if k >= len(src) || src[k] != ')' {
		return "", i, false
	}
	return src[j+1 : close-1], k + 1, true
}

func isCSSSpace(b byte) bool { return b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\f' }

func skipCSSSpace(src string, i int) int {
	for i < len(src) && isCSSSpace(src[i]) {
		i++
	}
	return i
}
