package preview

import (
	"fmt"
	"net/url"
	"strings"
)

// assetRefPrefix marks a reference to a file from the tenant's Catalog.
const assetRefPrefix = "asset:"

// isAssetRef reports whether value is a tenant asset reference.
func isAssetRef(value string) bool { return strings.HasPrefix(value, assetRefPrefix) }

// refPath returns the path part of an asset reference.
func refPath(value string) string { return strings.TrimPrefix(value, assetRefPrefix) }

// validateAssetPath checks that path is relative to the tenant root. A path may
// not be absolute, contain an empty segment, or contain "." or "..".
func validateAssetPath(path string) error {
	switch {
	case path == "":
		return fmt.Errorf("empty asset path")
	case strings.HasPrefix(path, "/"):
		return fmt.Errorf("absolute asset path")
	case isWindowsAbsolute(path):
		return fmt.Errorf("absolute asset path")
	}
	for _, seg := range strings.Split(path, "/") {
		switch {
		case seg == "":
			return fmt.Errorf("empty segment in asset path")
		case seg == "." || seg == "..":
			return fmt.Errorf("%q segment in asset path", seg)
		}
	}
	return nil
}

func isWindowsAbsolute(path string) bool {
	return len(path) >= 2 && path[1] == ':' && ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z'))
}

// unescapeReference undoes percent escaping html/template may apply to an
// attribute URL. Callers re-validate the decoded path, so an escape sequence
// cannot smuggle an empty, "." or ".." segment past validateAssetPath.
func unescapeReference(raw string) (string, error) {
	if !strings.Contains(raw, "%") {
		return raw, nil
	}
	decoded, err := url.PathUnescape(raw)
	if err != nil {
		return "", fmt.Errorf("escaped characters in asset path")
	}
	return decoded, nil
}

// isCSSMediaType reports whether mediaType is a text/css media type.
func isCSSMediaType(mediaType string) bool {
	base, _, _ := strings.Cut(strings.ToLower(mediaType), ";")
	return strings.TrimSpace(base) == "text/css"
}

// isImageMediaType reports whether mediaType is an image media type.
func isImageMediaType(mediaType string) bool {
	base, _, _ := strings.Cut(strings.ToLower(mediaType), ";")
	return strings.HasPrefix(base, "image/") && base != "image/"
}
