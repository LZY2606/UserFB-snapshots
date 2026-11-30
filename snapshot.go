package cors

import (
	"errors"
	"net/http"
	"strings"
	"sync/atomic"
)

// SnapshotCors is a multi-tenant CORS handler that applies one validated
// Options policy per tenant.
//
// The tenant of a request is resolved exactly once through the selector
// passed to NewSnapshotCors, and the policy snapshot active at the start of
// the request is used for the whole request: an in-flight request never
// observes a replacement performed by ReplacePolicies. ReplacePolicies swaps
// a whole policy generation atomically.
//
// Both actual and preflight requests reuse the origin, method, header and
// credential judgments of the underlying per-tenant Cors handler built with
// New. Requests whose tenant is unknown (including an empty selector result)
// take an explicit CORS-denial branch: no Access-Control-* headers are
// emitted, but the application handler keeps its usual invocation semantics
// (it still runs for actual requests; preflight requests remain standalone).
//
// Cache semantics: the request headers the tenant selector depends on must be
// declared up front so they can be advertised in Vary, alongside Origin and
// (for preflight) Access-Control-Request-Method and
// Access-Control-Request-Headers. When the selector declares no header
// dependency, its decision cannot be expressed as an HTTP cache key and the
// response is forced to Cache-Control: private, no-store even in shareable
// mode. A shareable view is only valid within a single policy generation:
// when a previous generation was cacheable and ReplacePolicies changes the
// policies, the caller must purge or invalidate every affected shared cache
// entry, because nothing in the request itself distinguishes policy
// generations.
type SnapshotCors struct {
	selectTenant func(*http.Request) string
	// Canonicalized, de-duplicated request headers the selector reads.
	varyHeaders []string
	shareable   bool
	current     atomic.Pointer[tenantSnapshot]
}

// tenantSnapshot is one immutable generation of per-tenant policies.
type tenantSnapshot struct {
	cors map[string]*Cors
}

var (
	errNilTenantSelector = errors.New("cors: NewSnapshotCors requires a non-nil selectTenant function")
	errNilPolicies       = errors.New("cors: policy snapshot must not be nil")
	errEmptyTenantKey    = errors.New("cors: policy snapshot contains an empty tenant key")
	errEmptyVaryHeader   = errors.New("cors: varyHeaders contains an empty header name")
)

// NewSnapshotCors creates a SnapshotCors from an already validated policy
// snapshot keyed by tenant, a server-side tenant selector, the request
// headers the selector depends on (varyHeaders), and whether responses may be
// stored by shared caches (shareable).
//
// Each Options value is turned into a Cors handler with New, so the existing
// origin, method, header and credential handling applies unchanged. A nil
// selector or policies map, an empty tenant key, or an empty varyHeaders
// entry results in an error.
//
// When shareable is false, every response is marked
// "Cache-Control: private, no-store"; directives already set by the
// application (e.g. max-age) are preserved and merged with those two
// directives. When shareable is true but varyHeaders is empty, the tenant
// decision cannot be keyed by an HTTP cache and the response is likewise
// marked private and no-store.
func NewSnapshotCors(
	policies map[string]Options,
	selectTenant func(*http.Request) string,
	varyHeaders []string,
	shareable bool,
) (*SnapshotCors, error) {
	if selectTenant == nil {
		return nil, errNilTenantSelector
	}
	snapshot, err := buildTenantSnapshot(policies)
	if err != nil {
		return nil, err
	}
	headers, err := normalizeVaryHeaders(varyHeaders)
	if err != nil {
		return nil, err
	}
	sc := &SnapshotCors{
		selectTenant: selectTenant,
		varyHeaders:  headers,
		shareable:    shareable,
	}
	sc.current.Store(snapshot)
	return sc, nil
}

// ReplacePolicies atomically swaps the whole policy snapshot. Requests
// already in flight keep using the generation they acquired; subsequent
// requests use the new one. It returns an error without touching the active
// snapshot when the new policies cannot be built.
//
// In shareable mode, a previously cacheable generation may still be served
// from shared caches; the caller is responsible for purging the affected
// cache entries when switching generations, since a shareable CORS view is
// only meaningful for one policy generation.
func (s *SnapshotCors) ReplacePolicies(policies map[string]Options) error {
	snapshot, err := buildTenantSnapshot(policies)
	if err != nil {
		return err
	}
	s.current.Store(snapshot)
	return nil
}

// Handler wraps h with the multi-tenant CORS middleware.
func (s *SnapshotCors) Handler(h http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// Resolve the policy generation and the tenant exactly once.
		snapshot := s.current.Load()
		tenant := s.selectTenant(r)
		c := snapshot.cors[tenant]
		preflight := r.Method == http.MethodOptions &&
			r.Header.Get("Access-Control-Request-Method") != ""

		rw := &snapshotResponseWriter{
			ResponseWriter: w,
			sc:             s,
			preflight:      preflight,
		}
		if preflight {
			if c != nil {
				// A nil c means an unknown tenant: the explicit CORS-denial
				// branch emits no Access-Control-* headers.
				c.handlePreflight(rw, r)
			}
			if c != nil && c.optionPassthrough {
				h.ServeHTTP(rw, r)
			} else {
				status := http.StatusNoContent
				if c != nil && c.optionsSuccessStatus != 0 {
					status = c.optionsSuccessStatus
				}
				rw.WriteHeader(status)
			}
		} else {
			if c != nil {
				c.handleActualRequest(rw, r)
			}
			h.ServeHTTP(rw, r)
		}
		rw.finalize()
	})
}

// cacheShareable reports whether shared caches may store the response.
// A selector without declared request-header dependencies may key off
// information an HTTP cache cannot express, so such decisions stay private.
func (s *SnapshotCors) cacheShareable() bool {
	return s.shareable && len(s.varyHeaders) > 0
}

func buildTenantSnapshot(policies map[string]Options) (*tenantSnapshot, error) {
	if policies == nil {
		return nil, errNilPolicies
	}
	byTenant := make(map[string]*Cors, len(policies))
	for tenant, opts := range policies {
		if tenant == "" {
			return nil, errEmptyTenantKey
		}
		byTenant[tenant] = New(opts)
	}
	return &tenantSnapshot{cors: byTenant}, nil
}

func normalizeVaryHeaders(headers []string) ([]string, error) {
	seen := make(map[string]bool, len(headers))
	normalized := make([]string, 0, len(headers))
	for _, header := range headers {
		name := strings.TrimSpace(header)
		if name == "" {
			return nil, errEmptyVaryHeader
		}
		canonical := http.CanonicalHeaderKey(name)
		key := strings.ToLower(canonical)
		if seen[key] {
			continue
		}
		seen[key] = true
		normalized = append(normalized, canonical)
	}
	return normalized, nil
}

// snapshotResponseWriter defers Vary and Cache-Control finalization until the
// status is written, so directives and Vary fields contributed by the
// application handler compose with the middleware's own.
type snapshotResponseWriter struct {
	http.ResponseWriter
	sc        *SnapshotCors
	preflight bool
	finalized bool
}

func (w *snapshotResponseWriter) WriteHeader(statusCode int) {
	w.finalize()
	w.ResponseWriter.WriteHeader(statusCode)
}

func (w *snapshotResponseWriter) Write(p []byte) (int, error) {
	w.finalize()
	return w.ResponseWriter.Write(p)
}

// Unwrap exposes the wrapped writer so http.ResponseController keeps access to
// Flusher, Hijacker and other optional ResponseWriter interfaces.
func (w *snapshotResponseWriter) Unwrap() http.ResponseWriter {
	return w.ResponseWriter
}

// Flush flushes buffered data after the cache headers have been finalized,
// when the underlying writer supports flushing.
func (w *snapshotResponseWriter) Flush() {
	w.finalize()
	if flusher, ok := w.ResponseWriter.(http.Flusher); ok {
		flusher.Flush()
	}
}

// finalize is idempotent and also invoked after the chain returns to cover
// handlers that never explicitly write a status.
func (w *snapshotResponseWriter) finalize() {
	if w.finalized {
		return
	}
	w.finalized = true
	headers := w.Header()

	required := make([]string, 0, len(w.sc.varyHeaders)+3)
	required = append(required, "Origin")
	if w.preflight {
		required = append(required,
			"Access-Control-Request-Method",
			"Access-Control-Request-Headers",
		)
	}
	required = append(required, w.sc.varyHeaders...)
	mergeVary(headers, required)

	if !w.sc.cacheShareable() {
		applyPrivateNoStore(headers)
	}
}

// mergeVary gives a shared cache the complete view of the request dimensions
// read for this response. Existing Vary fields are preserved, case-equivalent
// fields are kept once, and an existing wildcard Vary ("*") keeps its
// wildcard semantics instead of being diluted with concrete field names.
func mergeVary(headers http.Header, required []string) {
	for _, line := range headers.Values("Vary") {
		for _, field := range strings.Split(line, ",") {
			if strings.EqualFold(strings.TrimSpace(field), "*") {
				headers.Set("Vary", "*")
				return
			}
		}
	}
	seen := make(map[string]bool)
	tokens := make([]string, 0, len(required)+2)
	add := func(field string) {
		canonical := http.CanonicalHeaderKey(strings.TrimSpace(field))
		if canonical == "" {
			return
		}
		key := strings.ToLower(canonical)
		if seen[key] {
			return
		}
		seen[key] = true
		tokens = append(tokens, canonical)
	}
	for _, line := range headers.Values("Vary") {
		for _, field := range strings.Split(line, ",") {
			add(field)
		}
	}
	for _, field := range required {
		add(field)
	}
	headers.Set("Vary", strings.Join(tokens, ", "))
}

// applyPrivateNoStore forces a non-shareable response while preserving
// composable application directives: existing directives are kept (case
// insensitively de-duplicated), "public" is superseded by "private", and
// "private" and "no-store" are appended when absent.
func applyPrivateNoStore(headers http.Header) {
	seen := make(map[string]bool)
	tokens := make([]string, 0, 4)
	for _, line := range headers.Values("Cache-Control") {
		for _, directive := range strings.Split(line, ",") {
			directive = strings.TrimSpace(directive)
			if directive == "" {
				continue
			}
			key := strings.ToLower(strings.Split(directive, "=")[0])
			if key == "public" {
				continue
			}
			if seen[key] {
				continue
			}
			seen[key] = true
			tokens = append(tokens, directive)
		}
	}
	if !seen["private"] {
		tokens = append(tokens, "private")
	}
	if !seen["no-store"] {
		tokens = append(tokens, "no-store")
	}
	headers.Set("Cache-Control", strings.Join(tokens, ", "))
}
