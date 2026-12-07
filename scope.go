// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import (
	"errors"
	"fmt"
	"net/http"
)

type (
	// ScopeFactory lazily constructs a request-scoped resource.
	//
	// The returned resource is cached for the lifetime of the request: the factory
	// is invoked at most once for a given name within a request. The optional
	// release function is invoked exactly once, in reverse construction order,
	// when the outermost Router.ServeHTTP call is about to return. A nil release
	// function means the resource needs no explicit cleanup.
	//
	// The Context passed to the factory can be used to Resolve other registered
	// names, so resources may depend on each other. A factory may return an error
	// to signal construction failure; such a failure is not cached and a later
	// Resolve of the same name may retry the factory.
	ScopeFactory func(c *Context) (value interface{}, release func() error, err error)
)

// Sentinel errors returned by Context.Resolve. They can be tested with errors.Is.
var (
	// ErrDependencyMissing indicates that the requested name is not registered
	// with Router.RegisterScoped.
	ErrDependencyMissing = errors.New("routing: scoped dependency is not registered")
	// ErrDependencyCycle indicates that resolving a name indirectly resolves
	// the same name again while its factory is still running.
	ErrDependencyCycle = errors.New("routing: cyclic scoped dependency detected")
	// ErrDependencyClosed indicates that the requested resource has already been
	// marked as released (its release function has been or is about to be called)
	// and cannot be used or reconstructed within the same request.
	ErrDependencyClosed = errors.New("routing: scoped resource has already been released")
)

// scopeEntry is one successfully constructed resource in a request scope.
type scopeEntry struct {
	name     string
	value    interface{}
	release  func() error
	released bool
}

// requestScope holds the per-request construction cache, resolution chain and
// the ordered stack of successfully constructed resources. Every request gets
// a fresh instance, so pooled Contexts never share scope state.
type requestScope struct {
	router    *Router
	entries   []*scopeEntry          // construction order; also the LIFO release stack
	byName    map[string]*scopeEntry // successfully constructed resources
	resolving map[string]bool        // names whose factories are currently on the resolve chain
}

func newRequestScope(r *Router) *requestScope {
	return &requestScope{
		router:    r,
		byName:    make(map[string]*scopeEntry),
		resolving: make(map[string]bool),
	}
}

// resolve implements Context.Resolve against the per-request scope.
// Resolution is only supported synchronously within the handling request.
func (s *requestScope) resolve(c *Context, name string) (interface{}, error) {
	if entry, ok := s.byName[name]; ok {
		if entry.released {
			return nil, ErrDependencyClosed
		}
		return entry.value, nil
	}

	var factory ScopeFactory
	if s.router != nil {
		factory = s.router.scopes[name]
	}
	if factory == nil {
		return nil, ErrDependencyMissing
	}

	if s.resolving[name] {
		return nil, ErrDependencyCycle
	}

	s.resolving[name] = true
	value, release, err := factory(c)
	delete(s.resolving, name)
	if err != nil {
		// Construction failures are deliberately not cached: a later Resolve
		// (e.g. a retry) invokes the factory again.
		return nil, err
	}

	entry := &scopeEntry{name: name, value: value, release: release}
	s.byName[name] = entry
	s.entries = append(s.entries, entry)
	return value, nil
}

// responseTracker wraps the ResponseWriter handed to a request and records the
// first final response commit triggered by WriteHeader or Write.
type responseTracker struct {
	http.ResponseWriter
	committed bool
}

func (w *responseTracker) WriteHeader(statusCode int) {
	w.committed = true
	w.ResponseWriter.WriteHeader(statusCode)
}

func (w *responseTracker) Write(p []byte) (int, error) {
	w.committed = true
	return w.ResponseWriter.Write(p)
}

// isolatedResponse is a discard-only ResponseWriter used while an error handler
// runs against an already committed response. Writes made by the callback are
// isolated here and never reach the committed client response.
type isolatedResponse struct {
	header http.Header
}

func newIsolatedResponse() *isolatedResponse {
	return &isolatedResponse{header: make(http.Header)}
}

func (w *isolatedResponse) Header() http.Header {
	return w.header
}

func (w *isolatedResponse) WriteHeader(int) {}

func (w *isolatedResponse) Write(p []byte) (int, error) {
	return len(p), nil
}

// RegisterScoped registers a lazily constructed, request-scoped resource under
// the given name. Registration must happen before the router starts serving
// requests, just like route registration.
//
// It panics when name is empty, when factory is nil, or when a resource with
// the same name has already been registered.
func (r *Router) RegisterScoped(name string, factory ScopeFactory) {
	if name == "" {
		panic("routing: RegisterScoped requires a non-empty resource name")
	}
	if factory == nil {
		panic(fmt.Sprintf("routing: RegisterScoped(%q) requires a non-nil factory", name))
	}
	if r.scopes == nil {
		r.scopes = make(map[string]ScopeFactory)
	}
	if _, exists := r.scopes[name]; exists {
		panic(fmt.Sprintf("routing: scoped resource %q is already registered", name))
	}
	r.scopes[name] = factory
}

// Resolve returns the request-scoped resource registered under name.
//
// The factory for a name runs at most once per request on success; repeated
// calls return the same instance. Factories may resolve other names, which
// enables dependency graphs. Framework-detected resolution failures return the
// sentinel errors ErrDependencyMissing, ErrDependencyCycle or
// ErrDependencyClosed (usable with errors.Is); a factory's own construction
// error is returned as-is.
//
// Resolve only reports resolution failures; it never invokes
// Router.ScopeErrorHandler.
func (c *Context) Resolve(name string) (interface{}, error) {
	if c.scope == nil {
		c.scope = newRequestScope(c.router)
	}
	return c.scope.resolve(c, name)
}

// ResponseCommitted reports whether the first final HTTP response has been
// committed for the current request, either through Context.Write,
// Context.WriteWithStatus or a direct call to Response.Write/WriteHeader.
//
// Once true, the status code, headers and body of the response can no longer
// be changed by error handling: writes performed by a ScopeErrorHandler are
// isolated and discarded, and the default error outlet writes nothing.
func (c *Context) ResponseCommitted() bool {
	return c.commit != nil && c.commit.committed
}

// finalizeScopes runs the request scope lifecycle after the handler chain has
// returned to the outermost ServeHTTP. The chain error (if any) is reported
// first because it is produced first; resources are then released in reverse
// successful-construction order. Every release error, and every chain error,
// is dispatched through Router.ScopeErrorHandler in production order.
//
// The drain never stops after a release failure. Resources created by an error
// callback are pushed onto the release stack and therefore released before the
// remaining resources of the original construction stack.
func (r *Router) finalizeScopes(c *Context, chainErr error) {
	s := c.scope
	if chainErr != nil {
		r.dispatchScopeError(c, chainErr)
	}
	if s == nil {
		return
	}

	for len(s.entries) > 0 {
		// Pop the newest successfully constructed resource so the stack is
		// drained in reverse construction order. Anything created while an
		// error callback runs is appended on top and drained first.
		entry := s.entries[len(s.entries)-1]
		s.entries = s.entries[:len(s.entries)-1]

		// Mark the name released before invoking its release function so that
		// re-entrant Resolve calls (from a release closure or an error
		// callback) observe ErrDependencyClosed instead of reviving it.
		entry.released = true

		if entry.release == nil {
			continue
		}
		if err := entry.release(); err != nil {
			r.dispatchScopeError(c, err)
		}
	}
}

// dispatchScopeError routes one error produced by the handler chain or by a
// resource release through Router.ScopeErrorHandler when configured, otherwise
// through the Router's default error response.
//
// When the final response is already committed, writes made by the callback
// are redirected to a discard writer and the default outlet skips writing, so
// a committed response is never rewritten or appended to. A non-nil error
// returned by the callback is handled by the default outlet exactly once and
// is never fed back into the callback.
func (r *Router) dispatchScopeError(c *Context, err error) {
	if r.ScopeErrorHandler == nil {
		r.writeDefaultScopeError(c, err)
		return
	}

	if c.ResponseCommitted() {
		previous := c.Response
		c.Response = newIsolatedResponse()
		defer func() { c.Response = previous }()

		if callbackErr := r.ScopeErrorHandler(c, err); callbackErr != nil {
			r.writeDefaultScopeError(c, callbackErr)
		}
		return
	}

	if callbackErr := r.ScopeErrorHandler(c, err); callbackErr != nil {
		r.writeDefaultScopeError(c, callbackErr)
	}
}

// writeDefaultScopeError renders an error with the Router's default error
// format unless the response was already committed, in which case there is
// nothing safe left to write.
func (r *Router) writeDefaultScopeError(c *Context, err error) {
	if c.ResponseCommitted() {
		return
	}
	r.handleError(c, err)
}
