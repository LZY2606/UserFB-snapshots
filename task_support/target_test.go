package tasksupport

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"

	"github.com/rs/cors"
	"github.com/rs/cors/task_support/taskcheck"
)

const (
	originA = "https://docs.example"
	originB = "https://other.example"
)

// headerToken reports whether the list-based header key contains the want
// field (case-insensitive, comma-separated, whitespace-tolerant).
func headerToken(h http.Header, key, want string) bool {
	return countHeaderToken(h, key, want) > 0
}

func countHeaderToken(h http.Header, key, want string) int {
	n := 0
	for _, line := range h.Values(key) {
		for _, field := range strings.Split(line, ",") {
			if strings.EqualFold(strings.TrimSpace(field), want) {
				n++
			}
		}
	}
	return n
}

// ccToken reports whether a Cache-Control header carries the directive
// (ignoring any "=value" parameter).
func ccToken(value, directive string) bool {
	for _, field := range strings.Split(value, ",") {
		token := strings.TrimSpace(field)
		if name, _, ok := strings.Cut(token, "="); ok {
			token = name
		}
		if strings.EqualFold(token, directive) {
			return true
		}
	}
	return false
}

func tenantPolicies() map[string]cors.Options {
	return map[string]cors.Options{
		"blue":  {AllowedOrigins: []string{originA}, AllowedMethods: []string{http.MethodGet}},
		"green": {AllowedOrigins: []string{originB}, AllowedMethods: []string{http.MethodGet}},
	}
}

// TestPolicyNormal covers the happy path: same-origin cross-tenant isolation,
// actual and preflight handling, Vary composition and the legacy New entry
// point.
func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		lookups := 0
		selectTenant := func(r *http.Request) string {
			lookups++
			return r.Header.Get("X-Tenant")
		}
		// Mixed-case, duplicated selector headers canonicalize to one entry.
		sc, err := cors.NewSnapshotCors(tenantPolicies(), selectTenant,
			[]string{"x-tenant", "X-Tenant"}, true)
		c.Check(err == nil && sc != nil, "NewSnapshotCors accepts a valid snapshot")

		appCalled := 0
		handler := sc.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			appCalled++
			w.WriteHeader(http.StatusNoContent)
		}))

		do := func(method, tenant, origin string, varyPreset ...string) *httptest.ResponseRecorder {
			req := httptest.NewRequest(method, "https://service.example/page", nil)
			if origin != "" {
				req.Header.Set("Origin", origin)
			}
			if tenant != "" {
				req.Header.Set("X-Tenant", tenant)
			}
			if method == http.MethodOptions {
				req.Header.Set("Access-Control-Request-Method", http.MethodGet)
				// The Fetch standard guarantees lowercase ACRH field names;
				// the underlying judgment relies on that guarantee.
				req.Header.Set("Access-Control-Request-Headers", "x-requested-with")
			}
			rr := httptest.NewRecorder()
			for _, v := range varyPreset {
				rr.Header().Add("Vary", v)
			}
			before := lookups
			handler.ServeHTTP(rr, req)
			c.Check(lookups == before+1, "tenant selected exactly once for %s", method)
			return rr
		}

		// Actual requests: the same origin is allowed for blue but not green.
		blue := do(http.MethodGet, "blue", originA, "X-Existing")
		green := do(http.MethodGet, "green", originA)
		missing := do(http.MethodGet, "missing", originA)
		noOrigin := do(http.MethodGet, "blue", "")

		c.Check(blue.Code == http.StatusNoContent, "actual request reaches the app handler")
		c.Check(blue.Header().Get("Access-Control-Allow-Origin") == originA,
			"blue tenant allows its configured origin")
		c.Check(green.Header().Get("Access-Control-Allow-Origin") == "",
			"green tenant cannot inherit blue's allowed origin for the same origin")
		c.Check(missing.Header().Get("Access-Control-Allow-Origin") == "",
			"unknown tenant takes the explicit CORS-denial branch")
		c.Check(missing.Header().Get("Access-Control-Allow-Credentials") == "",
			"unknown tenant response carries no Access-Control-* headers")
		c.Check(noOrigin.Header().Get("Access-Control-Allow-Origin") == "",
			"origin-less request gets no allow-origin header")
		c.Check(appCalled == 4,
			"app handler keeps its usual invocation semantics for every actual request")

		actualCases := []struct {
			label      string
			rr         *httptest.ResponseRecorder
			presetKept bool
		}{
			{"blue", blue, true}, {"green", green, false},
			{"missing", missing, false}, {"no-origin", noOrigin, false},
		}
		for _, tc := range actualCases {
			c.Check(headerToken(tc.rr.Header(), "Vary", "Origin"),
				"%s actual response varies on Origin", tc.label)
			c.Check(headerToken(tc.rr.Header(), "Vary", "X-Tenant"),
				"%s actual response varies on the selector header", tc.label)
			c.Check(headerToken(tc.rr.Header(), "Vary", "X-Existing") == tc.presetKept,
				"%s actual response preserves pre-existing Vary fields", tc.label)
			c.Check(!headerToken(tc.rr.Header(), "Vary", "Access-Control-Request-Method"),
				"%s actual response does not vary on preflight-only dimensions", tc.label)
			c.Check(tc.rr.Header().Get("Cache-Control") == "",
				"%s shareable response is not forced into Cache-Control", tc.label)
		}

		// Case-equivalent Vary fields collapse to a single canonical token.
		dedup := do(http.MethodGet, "blue", originA, "x-tenant", "ORIGIN")
		c.Check(countHeaderToken(dedup.Header(), "Vary", "X-Tenant") == 1,
			"case-equivalent selector Vary field kept once")
		c.Check(countHeaderToken(dedup.Header(), "Vary", "Origin") == 1,
			"case-equivalent Origin Vary field kept once")

		// An existing wildcard Vary keeps its wildcard semantics.
		wild := do(http.MethodGet, "blue", originA, "*")
		c.Check(wild.Header().Get("Vary") == "*", "existing Vary=* preserves the wildcard")

		// Preflight requests stay standalone and reuse the same judgments.
		appCalled = 0
		pb := do(http.MethodOptions, "blue", originA)
		pg := do(http.MethodOptions, "green", originA)
		pm := do(http.MethodOptions, "missing", originA)
		c.Check(appCalled == 0, "standalone preflight requests never reach the app handler")
		for _, rr := range []*httptest.ResponseRecorder{pb, pg, pm} {
			c.Check(rr.Code == http.StatusNoContent, "preflight answers 204")
			c.Check(headerToken(rr.Header(), "Vary", "Origin"), "preflight varies on Origin")
			c.Check(headerToken(rr.Header(), "Vary", "X-Tenant"),
				"preflight varies on the selector header")
			c.Check(headerToken(rr.Header(), "Vary", "Access-Control-Request-Method"),
				"preflight varies on Access-Control-Request-Method")
			c.Check(headerToken(rr.Header(), "Vary", "Access-Control-Request-Headers"),
				"preflight varies on Access-Control-Request-Headers")
		}
		c.Check(pb.Header().Get("Access-Control-Allow-Origin") == originA,
			"blue preflight allows the origin")
		c.Check(pb.Header().Get("Access-Control-Allow-Methods") == http.MethodGet,
			"blue preflight answers with the requested method")
		c.Check(pb.Header().Get("Access-Control-Allow-Headers") == "x-requested-with",
			"blue preflight answers with the requested headers")
		c.Check(pg.Header().Get("Access-Control-Allow-Origin") == "",
			"green preflight rejects the origin without leaking blue's view")
		c.Check(pm.Header().Get("Access-Control-Allow-Origin") == "",
			"unknown tenant preflight rejects CORS")

		// The legacy entry point and options remain usable.
		legacy := cors.New(cors.Options{AllowedOrigins: []string{originA}})
		lh := legacy.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusNoContent)
		}))
		req := httptest.NewRequest(http.MethodGet, "https://service.example/", nil)
		req.Header.Set("Origin", originA)
		rr := httptest.NewRecorder()
		lh.ServeHTTP(rr, req)
		c.Check(rr.Header().Get("Access-Control-Allow-Origin") == originA,
			"legacy cors.New and its options still apply")
	})
}

// TestPolicyBoundary covers non-shareable caching, unkeyable selectors,
// generation swaps (including an in-flight request), failed replacements and
// constructor validation.
func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		selectTenant := func(r *http.Request) string { return r.Header.Get("X-Tenant") }

		// Constructor validation.
		_, err := cors.NewSnapshotCors(nil, selectTenant, []string{"X-Tenant"}, true)
		c.Check(err != nil, "nil policy snapshot rejected")
		_, err = cors.NewSnapshotCors(tenantPolicies(), nil, []string{"X-Tenant"}, true)
		c.Check(err != nil, "nil tenant selector rejected")
		_, err = cors.NewSnapshotCors(
			map[string]cors.Options{"": {AllowedOrigins: []string{originA}}},
			selectTenant, []string{"X-Tenant"}, true)
		c.Check(err != nil, "empty tenant key rejected")
		_, err = cors.NewSnapshotCors(tenantPolicies(), selectTenant,
			[]string{"X-Tenant", " "}, true)
		c.Check(err != nil, "empty vary header rejected")

		// Non-shareable mode: private, no-store while app directives compose.
		priv, err := cors.NewSnapshotCors(tenantPolicies(), selectTenant,
			[]string{"X-Tenant"}, false)
		c.Check(err == nil, "non-shareable snapshot builds")
		privHandler := priv.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Cache-Control", "max-age=60, public")
			w.WriteHeader(http.StatusOK)
		}))
		req := httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		req.Header.Set("Origin", originA)
		req.Header.Set("X-Tenant", "blue")
		rr := httptest.NewRecorder()
		privHandler.ServeHTTP(rr, req)
		cc := rr.Header().Get("Cache-Control")
		c.Check(ccToken(cc, "private"), "non-shareable response marked private")
		c.Check(ccToken(cc, "no-store"), "non-shareable response marked no-store")
		c.Check(strings.Contains(cc, "max-age=60"),
			"composable application Cache-Control directive retained: %q", cc)
		c.Check(!ccToken(cc, "public"), "public directive superseded by private: %q", cc)
		c.Check(headerToken(rr.Header(), "Vary", "Origin") &&
			headerToken(rr.Header(), "Vary", "X-Tenant"),
			"non-shareable response still advertises its full Vary view")

		// Directives already present are not duplicated.
		onceHandler := priv.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Set("Cache-Control", "no-store")
			w.WriteHeader(http.StatusOK)
		}))
		rr = httptest.NewRecorder()
		onceHandler.ServeHTTP(rr, req)
		cc = rr.Header().Get("Cache-Control")
		c.Check(countHeaderToken(rr.Header(), "Cache-Control", "no-store") == 1,
			"existing no-store kept once: %q", cc)
		c.Check(countHeaderToken(rr.Header(), "Cache-Control", "private") == 1,
			"private added once: %q", cc)

		// A denied response in non-shareable mode is both Vary-keyed and private.
		deniedReq := httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		deniedReq.Header.Set("Origin", originA)
		deniedReq.Header.Set("X-Tenant", "green")
		rr = httptest.NewRecorder()
		privHandler.ServeHTTP(rr, deniedReq)
		c.Check(rr.Header().Get("Access-Control-Allow-Origin") == "",
			"cross-tenant denied response carries no allow-origin")
		c.Check(headerToken(rr.Header(), "Vary", "Origin") &&
			headerToken(rr.Header(), "Vary", "X-Tenant"),
			"denied response still varies on origin and tenant to prevent cache reuse")
		c.Check(ccToken(rr.Header().Get("Cache-Control"), "private") &&
			ccToken(rr.Header().Get("Cache-Control"), "no-store"),
			"denied non-shareable response cannot be stored by shared caches")

		// Shareable mode with a selector that cannot be expressed as a cache key.
		unkeyable, err := cors.NewSnapshotCors(tenantPolicies(),
			func(r *http.Request) string { return "blue" }, nil, true)
		c.Check(err == nil, "header-independent selector accepted")
		unkeyedHandler := unkeyable.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusOK)
		}))
		req = httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		req.Header.Set("Origin", originA)
		rr = httptest.NewRecorder()
		unkeyedHandler.ServeHTTP(rr, req)
		c.Check(ccToken(rr.Header().Get("Cache-Control"), "private") &&
			ccToken(rr.Header().Get("Cache-Control"), "no-store"),
			"unkeyable tenant decision is explicitly not share-cacheable")
		c.Check(headerToken(rr.Header(), "Vary", "Origin"),
			"unkeyable response still varies on Origin")

		// Generation swap while a request is in flight: the request keeps the
		// generation it acquired; later requests see the new one.
		sc, err := cors.NewSnapshotCors(
			map[string]cors.Options{"blue": {AllowedOrigins: []string{originA}}},
			selectTenant, []string{"X-Tenant"}, true)
		c.Check(err == nil, "shareable snapshot for swap test builds")
		enter := make(chan struct{}, 1)
		release := make(chan struct{})
		blocking := sc.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			select {
			case enter <- struct{}{}:
			default:
			}
			<-release
			w.WriteHeader(http.StatusOK)
		}))
		inFlightReq := httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		inFlightReq.Header.Set("Origin", originA)
		inFlightReq.Header.Set("X-Tenant", "blue")
		inFlightRR := httptest.NewRecorder()
		var wg sync.WaitGroup
		wg.Add(1)
		go func() {
			defer wg.Done()
			blocking.ServeHTTP(inFlightRR, inFlightReq)
		}()
		<-enter
		swapErr := sc.ReplacePolicies(
			map[string]cors.Options{"blue": {AllowedOrigins: []string{originB}}})
		c.Check(swapErr == nil, "ReplacePolicies swaps a valid new generation")
		close(release)
		wg.Wait()
		c.Check(inFlightRR.Header().Get("Access-Control-Allow-Origin") == originA,
			"in-flight request keeps using its acquired policy generation")

		simple := sc.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusOK)
		}))
		oldOriginReq := httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		oldOriginReq.Header.Set("Origin", originA)
		oldOriginReq.Header.Set("X-Tenant", "blue")
		rr = httptest.NewRecorder()
		simple.ServeHTTP(rr, oldOriginReq)
		c.Check(rr.Header().Get("Access-Control-Allow-Origin") == "",
			"new generation denies the origin allowed by the previous one")

		newOriginReq := httptest.NewRequest(http.MethodGet, "https://service.example/page", nil)
		newOriginReq.Header.Set("Origin", originB)
		newOriginReq.Header.Set("X-Tenant", "blue")
		rr = httptest.NewRecorder()
		simple.ServeHTTP(rr, newOriginReq)
		c.Check(rr.Header().Get("Access-Control-Allow-Origin") == originB,
			"new generation allows its newly configured origin")

		// A failed replacement must not disturb the active generation.
		swapErr = sc.ReplacePolicies(
			map[string]cors.Options{"": {AllowedOrigins: []string{originA}}})
		c.Check(swapErr != nil, "invalid replacement rejected")
		rr = httptest.NewRecorder()
		simple.ServeHTTP(rr, newOriginReq.Clone(newOriginReq.Context()))
		c.Check(rr.Header().Get("Access-Control-Allow-Origin") == originB,
			"active generation unchanged after a failed replacement")

		// OptionsPassthrough keeps its preflight invocation semantics.
		pass, err := cors.NewSnapshotCors(map[string]cors.Options{
			"blue": {AllowedOrigins: []string{originA}, OptionsPassthrough: true},
		}, selectTenant, []string{"X-Tenant"}, false)
		c.Check(err == nil, "passthrough snapshot builds")
		passCalled := 0
		passHandler := pass.Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			passCalled++
			w.WriteHeader(http.StatusOK)
		}))
		preflight := httptest.NewRequest(http.MethodOptions, "https://service.example/page", nil)
		preflight.Header.Set("Origin", originA)
		preflight.Header.Set("X-Tenant", "blue")
		preflight.Header.Set("Access-Control-Request-Method", http.MethodGet)
		rr = httptest.NewRecorder()
		passHandler.ServeHTTP(rr, preflight)
		c.Check(passCalled == 1 && rr.Code == http.StatusOK,
			"OptionsPassthrough preflight reaches the app handler with its status")
	})
}
