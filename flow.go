// Package flow is a delightfully simple, readable, and tiny HTTP router for Go web applications. Its features include:
//
// * Use named parameters, wildcards and (optionally) regexp patterns in your routes.
// * Create route groups which use different middleware (a bit like chi).
// * Customizable handlers for 404 Not Found and 405 Method Not Allowed responses.
// * Automatic handling of OPTIONS and HEAD requests.
// * Works with http.Handler, http.HandlerFunc, and standard Go middleware.
//
// Example code:
//
//	package main
//
//	import (
//		"fmt"
//		"log"
//		"net/http"
//
//		"github.com/alexedwards/flow"
//	)
//
//	func main() {
//		mux := flow.New()
//
//		// The Use() method can be used to register middleware. Middleware declared at
//		// the top level will used on all routes (including error handlers and OPTIONS
//		// responses).
//		mux.Use(exampleMiddleware1)
//
//		// Routes can use multiple HTTP methods.
//		mux.HandleFunc("/profile/:name", exampleHandlerFunc1, "GET", "POST")
//
//		// Optionally, regular expressions can be used to enforce a specific pattern
//		// for a named parameter.
//		mux.HandleFunc("/profile/:name/:age|^[0-9]{1,3}$", exampleHandlerFunc2, "GET")
//
//		// The wildcard ... can be used to match the remainder of a request path.
//		// Notice that HTTP methods are also optional (if not provided, all HTTP
//		// methods will match the route).
//		mux.Handle("/static/...", exampleHandler)
//
//		// You can create route 'groups'.
//		mux.Group(func(mux *flow.Mux) {
//			// Middleware declared within in the group will only be used on the routes
//			// in the group.
//			mux.Use(exampleMiddleware2)
//
//			mux.HandleFunc("/admin", exampleHandlerFunc3, "GET")
//
//			// Groups can be nested.
//			mux.Group(func(mux *flow.Mux) {
//				mux.Use(exampleMiddleware3)
//
//				mux.HandleFunc("/admin/passwords", exampleHandlerFunc4, "GET")
//			})
//		})
//
//		err := http.ListenAndServe(":2323", mux)
//		log.Fatal(err)
//	}
package flow

import (
	"context"
	"errors"
	"net/http"
	"net/url"
	"regexp"
	"slices"
	"strings"
	"sync"
)

// AllMethods is a slice containing all HTTP request methods.
var AllMethods = []string{http.MethodGet, http.MethodHead, http.MethodPost, http.MethodPut, http.MethodPatch, http.MethodDelete, http.MethodConnect, http.MethodOptions, http.MethodTrace}

var (
	compiledRXPatterns   = map[string]*regexp.Regexp{}
	compiledRXPatternsMu sync.RWMutex
)

// Mux is a http.Handler which dispatches requests to different handlers.
type Mux struct {
	NotFound         http.Handler
	MethodNotAllowed http.Handler
	Options          http.Handler

	// TentativeMemoryLimit is the number of bytes a single tentative
	// buffer (the replayed request body, or one candidate's staged
	// response) may hold in memory before spilling to a temporary file.
	// A zero or negative value means use the default (32 KiB).
	TentativeMemoryLimit int64

	// TentativeTempFileLimit is the maximum number of bytes that a single
	// tentative buffer may write to its temporary file after the in-memory
	// limit is reached. The hard cap for any one buffer is therefore
	// TentativeMemoryLimit + TentativeTempFileLimit; a write that would
	// exceed it fails and terminates the request with a 500 Internal Server
	// Error instead of trying further candidates. Each buffer is limited
	// independently. A zero or negative value means use the default (1 MiB).
	TentativeTempFileLimit int64

	routes      *[]route
	middlewares []func(http.Handler) http.Handler
}

// New returns a new initialized Mux instance.
func New() *Mux {
	return &Mux{
		NotFound: http.NotFoundHandler(),
		MethodNotAllowed: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			http.Error(w, http.StatusText(http.StatusMethodNotAllowed), http.StatusMethodNotAllowed)
		}),
		Options: http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.WriteHeader(http.StatusNoContent)
		}),
		routes: &[]route{},
	}
}

// Handle registers a new handler for the given request path pattern and HTTP
// methods.
func (m *Mux) Handle(pattern string, handler http.Handler, methods ...string) {
	if slices.Contains(methods, http.MethodGet) && !slices.Contains(methods, http.MethodHead) {
		methods = append(methods, http.MethodHead)
	}

	if len(methods) == 0 {
		methods = AllMethods
	}

	for _, method := range methods {
		route := route{
			method:   strings.ToUpper(method),
			segments: strings.Split(pattern, "/"),
			wildcard: strings.HasSuffix(pattern, "/..."),
			handler:  m.wrap(handler),
		}

		*m.routes = append(*m.routes, route)
	}

	// Compile any regular expression patterns and add them to the
	// compiledRXPatterns map.
	for _, segment := range strings.Split(pattern, "/") {
		if strings.HasPrefix(segment, ":") {
			_, rxPattern, containsRx := strings.Cut(segment, "|")
			if containsRx {
				compiledRXPatternsMu.Lock()
				compiledRXPatterns[rxPattern] = regexp.MustCompile(rxPattern)
				compiledRXPatternsMu.Unlock()
			}
		}
	}
}

// HandleFunc is an adapter which allows using a http.HandlerFunc as a handler.
func (m *Mux) HandleFunc(pattern string, fn http.HandlerFunc, methods ...string) {
	m.Handle(pattern, fn, methods...)
}

// Use registers middleware with the Mux instance. Middleware must have the
// signature `func(http.Handler) http.Handler`.
func (m *Mux) Use(mw ...func(http.Handler) http.Handler) {
	m.middlewares = append(m.middlewares, mw...)
}

// Group is used to create 'groups' of routes in a Mux. Middleware registered
// inside the group will only be used on the routes in that group. See the
// example code at the start of the package documentation for how to use this
// feature.
func (m *Mux) Group(fn func(*Mux)) {
	mm := *m
	fn(&mm)
}

// ServeHTTP makes the router implement the http.Handler interface.
func (m *Mux) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	urlSegments := strings.Split(r.URL.EscapedPath(), "/")
	allowedMethods := []string{}

	// Matched tentative routes are collected first. They are only invoked
	// once it is known that no regular route matches the method, so that
	// regular routes retain their existing first-match-wins behavior.
	var tentativeRoutes []*route

	// A single isolated request is reused for matching tentative routes, so
	// the path values set while matching one candidate never leak onto the
	// real request. It is only cloned when at least one tentative route
	// exists.
	var probe *http.Request

	for _, rt := range *m.routes {
		if rt.tentative == nil {
			ctx, ok := rt.match(r.Context(), r, urlSegments)
			if ok {
				if r.Method == rt.method {
					rt.handler.ServeHTTP(w, r.WithContext(ctx))
					return
				}
				if !slices.Contains(allowedMethods, rt.method) {
					allowedMethods = append(allowedMethods, rt.method)
				}
			}
			continue
		}

		if probe == nil {
			probe = r.Clone(r.Context())
		}

		if _, ok := rt.match(probe.Context(), probe, urlSegments); ok {
			if r.Method == rt.method {
				tentativeRoutes = append(tentativeRoutes, &rt)
			} else if !slices.Contains(allowedMethods, rt.method) {
				allowedMethods = append(allowedMethods, rt.method)
			}
		}
	}

	if len(tentativeRoutes) > 0 {
		memLimit, fileLimit := m.tentativeLimits()
		trial := newTentativeTrial(memLimit, fileLimit)
		defer trial.cleanup()

		// Buffering the body once up front means every candidate reads the
		// same body from the beginning, including a candidate whose
		// predecessor consumed or only partially read it.
		if err := trial.bufferBody(r); err != nil {
			m.handleTentativeError(w)
			return
		}

		for _, rt := range tentativeRoutes {
			candReq, err := trial.candidateRequest(r)
			if err != nil {
				m.handleTentativeError(w)
				return
			}

			// Attach the per-candidate error holder before matching, so the
			// holder and any path values set while matching all live on the
			// same request and its context is never replaced afterwards.
			holderCtx, holder := withErrHolder(candReq.Context())
			candReq = candReq.WithContext(holderCtx)

			// Re-match on the candidate's own isolated request so the path
			// values land in its private storage rather than on the shared
			// request or a previous candidate.
			if _, ok := rt.match(candReq.Context(), candReq, urlSegments); !ok {
				continue
			}

			rw := newTentativeResponseWriter(memLimit, fileLimit)
			rt.handler.ServeHTTP(rw, candReq)

			if rw.failErr != nil {
				// A staged write failed (typically the buffering budget was
				// exceeded), so the attempt can no longer be committed. Do
				// not try any further candidates.
				rw.discard()
				m.handleTentativeError(w)
				return
			}

			switch err := holder.err; {
			case err == nil:
				// Accepted: commit the staged response to the real client
				// and stop. The trial cleanup removes the spool's temp file.
				rw.commit(w, trial)
				return
			case errors.Is(err, Decline):
				// Not an error: discard the staged output and let the next
				// candidate try with a fresh request and response.
				rw.discard()
				continue
			default:
				// A genuine handler error: terminate rather than continue.
				rw.discard()
				m.handleTentativeError(w)
				return
			}
		}

		// Every candidate for the request method declined. This is the
		// "all candidates refused" case, which falls through to NotFound
		// rather than 405. Give the shared request a fresh reader over the
		// buffered body so the NotFound handler can still read it.
		trial.restoreBody(r)
		m.wrap(m.NotFound).ServeHTTP(w, r)
		return
	}

	if len(allowedMethods) > 0 {
		w.Header().Set("Allow", strings.Join(append(allowedMethods, http.MethodOptions), ", "))
		if r.Method == http.MethodOptions {
			m.wrap(m.Options).ServeHTTP(w, r)
		} else {
			m.wrap(m.MethodNotAllowed).ServeHTTP(w, r)
		}
		return
	}

	m.wrap(m.NotFound).ServeHTTP(w, r)
}

// handleTentativeError terminates request processing after a tentative route
// failed with a genuine error (as opposed to Decline). Nothing from the
// failed attempt has reached the client, so a 500 response is safe. The
// middleware chain is not re-applied because it already ran for the failed
// candidate; running it again would execute request-scoped middleware twice.
func (m *Mux) handleTentativeError(w http.ResponseWriter) {
	http.Error(w, http.StatusText(http.StatusInternalServerError), http.StatusInternalServerError)
}

func (m *Mux) wrap(handler http.Handler) http.Handler {
	for i := len(m.middlewares) - 1; i >= 0; i-- {
		handler = m.middlewares[i](handler)
	}

	return handler
}

type route struct {
	method   string
	segments []string
	wildcard bool
	handler  http.Handler

	// tentative is non-nil only for routes registered via
	// HandleTentative. It is the adapter that runs the handler; the
	// handler's returned error (Decline or otherwise) is carried in the
	// per-candidate context rather than stored here, so the same route can
	// serve concurrent requests safely.
	tentative *tentativeAdapter
}

func (r *route) match(ctx context.Context, rq *http.Request, urlSegments []string) (context.Context, bool) {
	if !r.wildcard && len(urlSegments) != len(r.segments) {
		return ctx, false
	}

	for i, routeSegment := range r.segments {
		if i > len(urlSegments)-1 {
			return ctx, false
		}

		if routeSegment == "..." {
			rq.SetPathValue("...", strings.Join(urlSegments[i:], "/"))
			return ctx, true
		}

		if strings.HasPrefix(routeSegment, ":") {
			key, rxPattern, containsRx := strings.Cut(strings.TrimPrefix(routeSegment, ":"), "|")

			unescapedValue, err := url.QueryUnescape(urlSegments[i])
			if err != nil {
				return ctx, false
			}

			if containsRx {
				compiledRXPatternsMu.RLock()
				rx := compiledRXPatterns[rxPattern]
				compiledRXPatternsMu.RUnlock()

				if rx.MatchString(unescapedValue) {
					rq.SetPathValue(key, unescapedValue)
					continue
				}
			}

			if !containsRx && unescapedValue != "" {
				rq.SetPathValue(key, unescapedValue)
				continue
			}

			return ctx, false
		}

		if urlSegments[i] != routeSegment {
			return ctx, false
		}
	}

	return ctx, true
}
