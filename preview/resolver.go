package preview

import (
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"path"
	"strings"
)

type resourceKey struct {
	tenant string
	path   string
}

type plannedResource struct {
	key   resourceKey
	asset Asset
	data  []byte // private copy, immune to Catalog buffer reuse
	err   error
}

// resolver builds one complete resource plan for a single Preview call. It
// guarantees Catalog.Asset is called at most once per tenant/path and that
// every use of a resource shares the same copied bytes.
type resolver struct {
	tenant  string
	catalog Catalog

	assets   map[resourceKey]*plannedResource
	refs     map[string]resourceKey // raw reference text -> resolved key
	failed   map[string]error       // raw reference text -> failure
	expanded map[resourceKey]string // stylesheet with imports inlined
	images   []resourceKey
	imageSet map[resourceKey]bool
	errs     []error
}

func newResolver(tenant string, catalog Catalog) *resolver {
	return &resolver{
		tenant:   tenant,
		catalog:  catalog,
		assets:   make(map[resourceKey]*plannedResource),
		refs:     make(map[string]resourceKey),
		failed:   make(map[string]error),
		expanded: make(map[resourceKey]string),
		imageSet: make(map[resourceKey]bool),
	}
}

func (r *resolver) addErr(err error) { r.errs = append(r.errs, err) }

func (r *resolver) err() error {
	if len(r.errs) == 0 {
		return nil
	}
	return errors.Join(r.errs...)
}

// asset loads a resource into the plan. The returned bytes are a private copy
// so a Catalog that reuses or mutates its buffers cannot make projections
// inconsistent.
func (r *resolver) asset(key resourceKey) (*plannedResource, error) {
	if p, ok := r.assets[key]; ok {
		return p, p.err
	}
	asset, err := r.catalog.Asset(key.tenant, key.path)
	p := &plannedResource{key: key, asset: asset}
	if err != nil {
		p.err = fmt.Errorf("tenant %s: asset %q: %w", key.tenant, key.path, err)
	} else {
		p.data = append([]byte(nil), asset.Data...)
	}
	r.assets[key] = p
	return p, p.err
}

// resolveRef maps a raw reference (the text after "asset:") to a key. Because
// html/template percent-escapes URL attribute values, the literal path is tried
// first and a percent-decoded path second. Both candidates are validated so
// escape sequences cannot smuggle an empty, "." or ".." segment into a path.
func (r *resolver) resolveRef(raw string, chain []string) (resourceKey, error) {
	if key, ok := r.refs[raw]; ok {
		return key, nil
	}
	if err, ok := r.failed[raw]; ok {
		return resourceKey{}, err
	}

	var candidates []string
	if validateAssetPath(raw) == nil {
		candidates = append(candidates, raw)
	}
	decoded, decErr := unescapeReference(raw)
	if decErr == nil && decoded != raw && validateAssetPath(decoded) == nil {
		candidates = append(candidates, decoded)
	}

	var lastErr error
	for _, candidate := range candidates {
		key := resourceKey{tenant: r.tenant, path: candidate}
		if _, err := r.asset(key); err == nil {
			r.refs[raw] = key
			return key, nil
		} else {
			lastErr = err
		}
	}

	var err error
	switch {
	case len(candidates) > 0:
		err = fmt.Errorf("%w (reference chain %s)", lastErr, chainString(chain))
	case decErr != nil:
		err = fmt.Errorf("tenant %s: asset %q: invalid path (reference chain %s)", r.tenant, raw, chainString(chain))
	default:
		err = fmt.Errorf("tenant %s: asset %q: invalid path: %v (reference chain %s)",
			r.tenant, raw, validateAssetPath(decoded), chainString(chain))
	}
	r.failed[raw] = err
	return resourceKey{}, err
}

// noteImage records the first use of an image so inline parts are emitted once
// per tenant/path identity, in first-reference order.
func (r *resolver) noteImage(key resourceKey) {
	if r.imageSet[key] {
		return
	}
	r.imageSet[key] = true
	r.images = append(r.images, key)
}

// image resolves an image reference, checks its media type, and records it as
// an inline image. Failures are collected on the resolver; planning continues
// so every reachable resource is inspected.
func (r *resolver) image(raw string, chain []string) (*plannedResource, bool) {
	key, err := r.resolveRef(raw, chain)
	if err != nil {
		r.addErr(err)
		return nil, false
	}
	p, err := r.asset(key)
	if err != nil {
		r.addErr(fmt.Errorf("%w (reference chain %s)", err, chainString(chain)))
		return nil, false
	}
	if !isImageMediaType(p.asset.MediaType) {
		r.addErr(fmt.Errorf("tenant %s: asset %q (reference chain %s): media type %q is not image/*",
			r.tenant, key.path, chainString(chain), p.asset.MediaType))
		return nil, false
	}
	r.noteImage(key)
	return p, true
}

// expandCSS validates a CSS fragment and replaces its asset @import statements
// in place with the recursively expanded stylesheet, in import order. When
// expand is false (a style attribute, where @import is not valid) the imported
// stylesheet is still validated and planned but the statement is dropped.
// Image references stay in their original spelling and are projected later.
func (r *resolver) expandCSS(css string, chain []string, expand bool) string {
	imports, refs := scanCSS(css)
	for _, ref := range refs {
		r.image(refPath(ref.raw), chain)
	}

	var repls []replacement
	for _, imp := range imports {
		childRaw := refPath(imp.ref)
		child, err := r.resolveRef(childRaw, chain)
		if err != nil {
			// resolveRef records the failure with the full chain.
			repls = append(repls, replacement{start: imp.start, end: imp.end})
			continue
		}
		p, err := r.asset(child)
		if err != nil {
			r.addErr(fmt.Errorf("%w (reference chain %s)", err, chainString(append(chain, child.path))))
			repls = append(repls, replacement{start: imp.start, end: imp.end})
			continue
		}
		if !isCSSMediaType(p.asset.MediaType) {
			r.addErr(fmt.Errorf("tenant %s: asset %q (reference chain %s): media type %q is not text/css",
				r.tenant, child.path, chainString(append(chain, child.path)), p.asset.MediaType))
			repls = append(repls, replacement{start: imp.start, end: imp.end})
			continue
		}
		text := ""
		if expand {
			text = r.stylesheet(child, chain)
		} else if containsPath(chain, child.path) {
			r.addErr(cycleError(r.tenant, append(chain, child.path)))
		}
		repls = append(repls, replacement{start: imp.start, end: imp.end, text: text})
	}
	return applyReplacements(css, repls)
}

// stylesheet returns an imported stylesheet with its imports inlined. Only a
// path repeated on the current recursion chain is a cycle; a stylesheet reached
// from two unrelated places is legal and expanded each time.
func (r *resolver) stylesheet(key resourceKey, chain []string) string {
	if text, ok := r.expanded[key]; ok {
		return text
	}
	if containsPath(chain, key.path) {
		r.addErr(cycleError(r.tenant, append(chain, key.path)))
		return ""
	}
	p, err := r.asset(key)
	if err != nil {
		r.addErr(fmt.Errorf("%w (reference chain %s)", err, chainString(append(chain, key.path))))
		return ""
	}
	text := r.expandCSS(string(p.data), append(chain, key.path), true)
	r.expanded[key] = text
	return text
}

// linkStylesheet resolves a <link rel="stylesheet" href="asset:..."> target and
// returns its fully inlined text.
func (r *resolver) linkStylesheet(raw string, chain []string) (string, bool) {
	key, err := r.resolveRef(raw, chain)
	if err != nil {
		return "", false
	}
	p, err := r.asset(key)
	if err != nil {
		r.addErr(fmt.Errorf("%w (reference chain %s)", err, chainString(append(chain, key.path))))
		return "", false
	}
	if !isCSSMediaType(p.asset.MediaType) {
		r.addErr(fmt.Errorf("tenant %s: asset %q (reference chain %s): media type %q is not text/css",
			r.tenant, key.path, chainString(append(chain, key.path)), p.asset.MediaType))
		return "", false
	}
	if containsPath(chain, key.path) {
		r.addErr(cycleError(r.tenant, append(chain, key.path)))
		return "", false
	}
	return r.stylesheet(key, chain), true
}

// projectCSS rewrites image references in expanded CSS to data URIs
// (cid=false) or cid references (cid=true), keeping the url("...") form.
func (r *resolver) projectCSS(css string, chain []string, cid bool) (string, bool) {
	_, refs := scanCSS(css)
	var repls []replacement
	for _, ref := range refs {
		key, err := r.resolveRef(refPath(ref.raw), chain)
		if err != nil {
			r.addErr(err)
			return "", false
		}
		p, err := r.asset(key)
		if err != nil || !isImageMediaType(p.asset.MediaType) {
			r.addErr(fmt.Errorf("tenant %s: asset %q: unavailable image (reference chain %s)",
				r.tenant, key.path, chainString(chain)))
			return "", false
		}
		repls = append(repls, replacement{start: ref.start, end: ref.end, text: `url("` + imageProjection(p, cid) + `")`})
	}
	return applyReplacements(css, repls), true
}

// planHTML scans rendered HTML, builds the complete resource plan and produces
// both projections. Browser HTML uses base64 data URIs; mail HTML uses cid
// references. Both derive from the same resolved copies.
func (r *resolver) planHTML(src string) (browser, mail string, err error) {
	var browserRepls, mailRepls []replacement
	chain := []string{"html"}

	for _, item := range scanHTML(src) {
		switch item.kind {
		case itemImgSrc:
			raw, ok := attributeAssetPath(item.value)
			if !ok {
				continue
			}
			p, ok := r.image(raw, chain)
			if !ok {
				continue
			}
			browserRepls = append(browserRepls, replacement{start: item.start, end: item.end, text: imageProjection(p, false)})
			mailRepls = append(mailRepls, replacement{start: item.start, end: item.end, text: imageProjection(p, true)})

		case itemStyleAttr:
			css := r.expandCSS(htmlUnescape(item.value), chain, false)
			b, ok := r.projectCSS(css, chain, false)
			if !ok {
				continue
			}
			m, ok := r.projectCSS(css, chain, true)
			if !ok {
				continue
			}
			browserRepls = append(browserRepls, replacement{start: item.start, end: item.end, text: htmlEscapeAttr(b)})
			mailRepls = append(mailRepls, replacement{start: item.start, end: item.end, text: htmlEscapeAttr(m)})

		case itemStyleElement:
			css := r.expandCSS(item.value, chain, true)
			b, ok := r.projectCSS(css, chain, false)
			if !ok {
				continue
			}
			m, ok := r.projectCSS(css, chain, true)
			if !ok {
				continue
			}
			browserRepls = append(browserRepls, replacement{start: item.start, end: item.end, text: b})
			mailRepls = append(mailRepls, replacement{start: item.start, end: item.end, text: m})

		case itemStylesheetLink:
			raw, ok := attributeAssetPath(item.pathRaw)
			if !ok {
				continue
			}
			css, ok := r.linkStylesheet(raw, chain)
			if !ok {
				continue
			}
			b, ok := r.projectCSS(css, chain, false)
			if !ok {
				continue
			}
			m, ok := r.projectCSS(css, chain, true)
			if !ok {
				continue
			}
			browserRepls = append(browserRepls, replacement{start: item.start, end: item.end, text: "<style>" + b + "</style>"})
			mailRepls = append(mailRepls, replacement{start: item.start, end: item.end, text: "<style>" + m + "</style>"})
		}
	}

	browser = applyReplacements(src, browserRepls)
	mail = applyReplacements(src, mailRepls)
	return browser, mail, r.err()
}

// attributeAssetPath decodes an HTML-escaped attribute value and returns the
// asset path when the value is a tenant reference.
func attributeAssetPath(value string) (string, bool) {
	value = htmlUnescape(value)
	if !isAssetRef(value) {
		return "", false
	}
	return refPath(value), true
}

func containsPath(chain []string, p string) bool {
	for _, s := range chain {
		if s == p {
			return true
		}
	}
	return false
}

func chainString(chain []string) string { return strings.Join(chain, " -> ") }

func cycleError(tenant string, chain []string) error {
	return fmt.Errorf("tenant %s: stylesheet cycle in reference chain %s", tenant, chainString(chain))
}

// cidFor derives the stable Content-ID for an image identity.
func cidFor(key resourceKey) string {
	sum := sha256.Sum256([]byte(key.tenant + "\x00" + key.path))
	return hex.EncodeToString(sum[:])[:32] + "@preview"
}

func dataURI(asset Asset) string {
	return "data:" + asset.MediaType + ";base64," + base64.StdEncoding.EncodeToString(asset.Data)
}

// imageProjection returns the URI substituted for an image reference.
func imageProjection(p *plannedResource, cid bool) string {
	if cid {
		return "cid:" + cidFor(p.key)
	}
	return dataURI(p.asset)
}

func fileName(p string) string { return path.Base(p) }
