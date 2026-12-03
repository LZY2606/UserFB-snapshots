// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import (
	"errors"
	"net/http"
)

// ScopeFactory creates a request-scoped resource lazily.
//
// The factory receives the current request context and returns the resource
// value, an optional release function, and an error. The release function is
// called exactly once when the request finishes, unless the factory fails. A
// failed factory is not cached, so a later Resolve call for the same name will
// invoke the factory again.
//
// A factory may call Context.Resolve to depend on other scoped resources.
type ScopeFactory func(*Context) (interface{}, func() error, error)

var (
	// ErrDependencyMissing is returned when Resolve is called for a name that
	// has not been registered with Router.RegisterScoped.
	ErrDependencyMissing = errors.New("routing: scoped dependency is not registered")

	// ErrDependencyCycle is returned when resolving a name would require the
	// same name to be resolved again before its factory has finished.
	ErrDependencyCycle = errors.New("routing: scoped dependency cycle")

	// ErrDependencyClosed is returned when Resolve is called for a name that
	// has already been released.
	ErrDependencyClosed = errors.New("routing: scoped dependency is already released")
)

type scopeEntry struct {
	name     string
	value    interface{}
	release  func() error
	released bool
}

// scopeState holds the per-request construction cache and release stack.
type scopeState struct {
	entries   map[string]*scopeEntry
	order     []*scopeEntry
	resolving map[string]bool
}

func newScopeState() *scopeState {
	return &scopeState{
		entries:   make(map[string]*scopeEntry),
		resolving: make(map[string]bool),
	}
}

// Resolve returns the request-scoped resource registered under the given name,
// constructing it lazily on first use during the current request.
//
// A successful construction is cached for the lifetime of the request, so the
// same instance is returned to every caller and the factory runs only once.
// Failed constructions are not cached. Resolve returns ErrDependencyMissing for
// unregistered names, ErrDependencyCycle when a factory depends on itself
// (directly or indirectly), and ErrDependencyClosed for names that have already
// been released.
func (c *Context) Resolve(name string) (interface{}, error) {
	if c.router == nil {
		return nil, ErrDependencyMissing
	}
	factory, ok := c.router.scoped[name]
	if !ok {
		return nil, ErrDependencyMissing
	}

	if c.scope == nil {
		c.scope = newScopeState()
	}
	s := c.scope

	if e := s.entries[name]; e != nil {
		if e.released {
			return nil, ErrDependencyClosed
		}
		return e.value, nil
	}

	if s.resolving[name] {
		return nil, ErrDependencyCycle
	}

	s.resolving[name] = true
	defer delete(s.resolving, name)

	value, release, err := factory(c)
	if err != nil {
		// Do not cache failed constructions. Any dependency that the factory
		// managed to construct before failing still belongs to this request.
		return nil, err
	}

	e := &scopeEntry{name: name, value: value, release: release}
	s.entries[name] = e
	s.order = append(s.order, e)
	return value, nil
}

// ResponseCommitted reports whether the final response has been committed by a
// call to Context.Write, Context.WriteWithStatus, or a direct Write/WriteHeader
// call on Context.Response.
func (c *Context) ResponseCommitted() bool {
	return c.committed
}

// isolateResponse replaces the response writer with a discard writer when the
// response has already been committed. The returned function restores the
// original writer.
func (c *Context) isolateResponse() func() {
	if !c.committed {
		return func() {}
	}
	original := c.Response
	c.Response = &discardResponseWriter{header: make(http.Header)}
	return func() {
		c.Response = original
	}
}

// discardResponseWriter swallows all writes and header modifications so that an
// error handler cannot alter an already committed response.
type discardResponseWriter struct {
	header http.Header
}

func (w *discardResponseWriter) Header() http.Header {
	return w.header
}

func (w *discardResponseWriter) WriteHeader(int) {}

func (w *discardResponseWriter) Write(p []byte) (int, error) {
	return len(p), nil
}

// commitResponseWriter records the first final response write made through the
// Context.Response field, including writes performed directly by handlers.
type commitResponseWriter struct {
	http.ResponseWriter
	c *Context
}

func (w *commitResponseWriter) WriteHeader(statusCode int) {
	w.c.committed = true
	w.ResponseWriter.WriteHeader(statusCode)
}

func (w *commitResponseWriter) Write(p []byte) (int, error) {
	w.c.committed = true
	return w.ResponseWriter.Write(p)
}

// scopeConfigured reports whether the router has opted into request scoping
// behavior, either through resource registration or an error callback.
func (r *Router) scopeConfigured() bool {
	return len(r.scoped) > 0 || r.ScopeErrorHandler != nil
}

// handleScopedError dispatches an error to ScopeErrorHandler if one is
// configured, or to the default error handler otherwise. When the callback
// returns a non-nil error, the default handler renders that value instead and
// the callback is not invoked again.
func (r *Router) handleScopedError(c *Context, err error) {
	if r.ScopeErrorHandler == nil {
		restore := c.isolateResponse()
		r.handleError(c, err)
		restore()
		return
	}

	var callbackErr error
	func() {
		restore := c.isolateResponse()
		defer restore()
		callbackErr = r.ScopeErrorHandler(c, err)
	}()

	if callbackErr != nil {
		restore := c.isolateResponse()
		r.handleError(c, callbackErr)
		restore()
	}
}

// finishScope handles the handler chain error and then drains the release
// stack in reverse construction order. Callback-created resources are appended
// to the stack and therefore released before the resources that were already
// waiting. Every resource is marked released before its release function runs,
// and draining continues even when a release function fails.
func (r *Router) finishScope(c *Context, chainErr error) {
	if chainErr != nil {
		r.handleScopedError(c, chainErr)
	}

	s := c.scope
	if s == nil {
		return
	}

	for len(s.order) > 0 {
		last := len(s.order) - 1
		e := s.order[last]
		s.order = s.order[:last]
		if e.released {
			continue
		}
		e.released = true
		if e.release == nil {
			continue
		}
		if err := e.release(); err != nil {
			r.handleScopedError(c, err)
		}
	}
}
