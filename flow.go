// Package flow is a delightfully simple, readable, and tiny HTTP router for Go web applications. Its features include:
//
//   - Use named parameters, wildcards and (optionally) regexp patterns in your routes.
//   - Create route groups which use different middleware (a bit like chi).
//   - Customizable handlers for 404 Not Found and 405 Method Not Allowed responses.
//   - Automatic handling of OPTIONS and HEAD requests.
//   - Tentative routing: handlers can explicitly accept or decline a request, so
//     one path can be served by different content handlers (e.g. chosen by
//     Content-Type). See Mux.ProbeHandler and Mux.ProbeHandlerFunc.
//   - Works with http.Handler, http.HandlerFunc, and standard Go middleware.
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

	// ProbeMemoryLimit and ProbeDiskLimit set the per-probe buffering limits
	// used by routes registered with ProbeHandler or ProbeHandlerFunc. The
	// request body and response written while probing are kept in memory up to
	// ProbeMemoryLimit bytes and spill into temporary files up to
	// ProbeDiskLimit additional bytes. Exceeding either limit aborts the request
	// with a 500 response and no further probe routes are tried.
	//
	// Zero values select defaults of 8 MiB memory and 64 MiB disk. Changes only
	// affect probe routes registered afterwards.
	ProbeMemoryLimit int64
	ProbeDiskLimit   int64
	// ProbeTempDir is the directory for probe overflow files. The zero value
	// selects os.TempDir().
	ProbeTempDir string

	routes      *[]route
	probeRoutes *[]probeRoute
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
		routes:      &[]route{},
		probeRoutes: &[]probeRoute{},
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
	m.compilePattern(pattern)
}

// compilePattern compiles any regular expression patterns in pattern and adds
// them to the compiledRXPatterns map.
func (m *Mux) compilePattern(pattern string) {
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

// wrap applies the Mux's middleware to handler.
func (m *Mux) wrap(handler http.Handler) http.Handler {
	return wrapMiddleware(m.middlewares, handler)
}

func wrapMiddleware(middlewares []func(http.Handler) http.Handler, handler http.Handler) http.Handler {
	for i := len(middlewares) - 1; i >= 0; i-- {
		handler = middlewares[i](handler)
	}

	return handler
}

// ServeHTTP makes the router implement the http.Handler interface.
func (m *Mux) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	urlSegments := strings.Split(r.URL.EscapedPath(), "/")
	allowedMethods := []string{}

	for _, route := range *m.routes {
		ctx, ok := route.match(r.Context(), r, urlSegments)
		if ok {
			if r.Method == route.method {
				route.handler.ServeHTTP(w, r.WithContext(ctx))
				return
			}
			if !slices.Contains(allowedMethods, route.method) {
				allowedMethods = append(allowedMethods, route.method)
			}
		}
	}

	// Ordinary routes always win. Only when none matched is the probational
	// routing interface consulted. If at least one probe candidate ran and
	// declined, the request finishes as NotFound: Declining is not an error.
	handled, tried := m.tryProbeRoutes(w, r, urlSegments, &allowedMethods)
	if handled {
		return
	}
	if tried {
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

type route struct {
	method   string
	segments []string
	wildcard bool
	handler  http.Handler
}

func (r *route) match(ctx context.Context, rq *http.Request, urlSegments []string) (context.Context, bool) {
	return ctx, matchSegments(rq, urlSegments, r.segments, r.wildcard)
}

// matchSegments reports whether urlSegments match the route, recording named
// parameters on rq when they do. It is shared by ordinary and probe routes.
func matchSegments(rq *http.Request, urlSegments, segments []string, wildcard bool) bool {
	if !wildcard && len(urlSegments) != len(segments) {
		return false
	}

	for i, routeSegment := range segments {
		if i > len(urlSegments)-1 {
			return false
		}

		if routeSegment == "..." {
			rq.SetPathValue("...", strings.Join(urlSegments[i:], "/"))
			return true
		}

		if strings.HasPrefix(routeSegment, ":") {
			key, rxPattern, containsRx := strings.Cut(strings.TrimPrefix(routeSegment, ":"), "|")

			unescapedValue, err := url.QueryUnescape(urlSegments[i])
			if err != nil {
				return false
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

			return false
		}

		if urlSegments[i] != routeSegment {
			return false
		}
	}

	return true
}
