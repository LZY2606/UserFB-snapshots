// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import (
	"errors"
	"fmt"
)

// ScopeFactory lazily constructs a request-scoped resource.
//
// The returned value is shared by every Resolve call for the same name within
// the same request. The optional release function is invoked, in reverse
// construction order and exactly once per successfully constructed resource,
// when the outermost Router.ServeHTTP call is about to return. A non-nil error
// returned by the factory means construction failed; the failure is not cached
// and a later Resolve call invokes the factory again.
type ScopeFactory func(*Context) (value interface{}, release func() error, err error)

// Request scope resolution errors. Use errors.Is to identify them.
var (
	// ErrDependencyMissing is returned by Context.Resolve when no scope
	// factory is registered under the requested name.
	ErrDependencyMissing = errors.New("routing: request scope dependency is not registered")

	// ErrDependencyCycle is returned by Context.Resolve when resolving a name
	// re-enters a factory that is already being constructed on the same
	// synchronous resolution chain.
	ErrDependencyCycle = errors.New("routing: request scope dependency cycle detected")

	// ErrDependencyClosed is returned by Context.Resolve when the requested
	// resource has already been marked as released during scope drainage.
	ErrDependencyClosed = errors.New("routing: request scope dependency has already been released")
)

// scopeResource is one successfully constructed request-scoped resource.
type scopeResource struct {
	name    string
	value   interface{}
	release func() error
	closed  bool
}

// requestScope holds the resolution state of a single HTTP request.
// It is created fresh for every request and is never shared between requests.
// Resolution is only supported synchronously within the request goroutine.
type requestScope struct {
	ctx       *Context
	factories map[string]ScopeFactory

	// byName indexes every successfully constructed resource, including the
	// ones already released, so that resolving a closed name reports
	// ErrDependencyClosed instead of reconstructing it.
	byName map[string]*scopeResource

	// stack is the successful construction order. Drainage pops from the end,
	// so resources are released in reverse construction order. Resources
	// created while an error is being handled are pushed on top and therefore
	// take priority over the remaining resources of the original stack.
	stack []*scopeResource

	// chain is the currently executing factory resolution chain, used for
	// cycle detection.
	chain []string
}

func newRequestScope(r *Router, c *Context) *requestScope {
	var factories map[string]ScopeFactory
	if r != nil {
		factories = r.scopeFactories
	}
	return &requestScope{
		ctx:       c,
		factories: factories,
		byName:    make(map[string]*scopeResource),
	}
}

// resolve implements Context.Resolve.
func (s *requestScope) resolve(name string) (interface{}, error) {
	if res, ok := s.byName[name]; ok {
		if res.closed {
			return nil, fmt.Errorf("%w: %q", ErrDependencyClosed, name)
		}
		return res.value, nil
	}

	for _, active := range s.chain {
		if active == name {
			return nil, fmt.Errorf("%w: %q", ErrDependencyCycle, name)
		}
	}

	factory := s.factories[name]
	if factory == nil {
		return nil, fmt.Errorf("%w: %q", ErrDependencyMissing, name)
	}

	s.chain = append(s.chain, name)
	// Pop the chain even if the factory panics while unwinding, so the scope
	// state stays consistent for any in-request recovery.
	defer func() {
		s.chain = s.chain[:len(s.chain)-1]
	}()

	value, release, err := factory(s.ctx)
	if err != nil {
		// Construction failure is intentionally not cached: the next Resolve
		// call runs the factory again.
		return nil, err
	}

	res := &scopeResource{name: name, value: value, release: release}
	s.byName[name] = res
	s.stack = append(s.stack, res)
	return value, nil
}

// drain releases all successfully constructed resources in reverse
// construction order. Each resource is marked released before its release
// function is called, so re-entrant Resolve calls observe the closed state.
// Release errors are dispatched to the router's scope error handler (or the
// default error exit) as they occur; drainage never stops after a failure.
func (s *requestScope) drain(r *Router) {
	for len(s.stack) > 0 {
		last := len(s.stack) - 1
		res := s.stack[last]
		s.stack = s.stack[:last]

		res.closed = true
		if res.release != nil {
			if err := res.release(); err != nil {
				r.dispatchScopeError(s.ctx, err)
			}
		}
	}
}

// RegisterScoped registers a lazily constructed request-scoped resource factory
// under the given name. Registration must happen before the router starts
// serving requests. An empty name, a nil factory or a duplicate name cause a
// panic, as they are programming errors that must be fixed at setup time.
func (r *Router) RegisterScoped(name string, factory ScopeFactory) {
	if name == "" {
		panic("routing: RegisterScoped requires a non-empty resource name")
	}
	if factory == nil {
		panic(fmt.Sprintf("routing: RegisterScoped: factory for resource %q must not be nil", name))
	}
	if r.scopeFactories == nil {
		r.scopeFactories = make(map[string]ScopeFactory)
	}
	if _, exists := r.scopeFactories[name]; exists {
		panic(fmt.Sprintf("routing: RegisterScoped: duplicate resource name %q", name))
	}
	r.scopeFactories[name] = factory
}

// finishRequest runs the error handling and the request-scope shutdown for a
// request whose handler chain has completed. The chain error, if any, is
// dispatched first while every resource is still alive; resources are then
// drained in reverse construction order.
func (r *Router) finishRequest(c *Context, chainErr error) {
	if chainErr != nil {
		r.dispatchScopeError(c, chainErr)
	}
	if c.scope != nil {
		c.scope.drain(r)
	}
}

// dispatchScopeError delivers an error produced by the handler chain or by a
// resource release to ScopeErrorHandler when one is configured, and otherwise
// to the default error response. The handler is invoked once per error, in
// production order. A non-nil error returned by the handler falls through to
// the default error response without invoking the handler again.
func (r *Router) dispatchScopeError(c *Context, err error) {
	if r.ScopeErrorHandler == nil {
		r.writeDefaultError(c, err)
		return
	}

	tracker := c.tracker
	if tracker.Committed() {
		// The response is already final: isolate every write performed by the
		// error callback so committed status, headers and body cannot be
		// rewritten. The callback still runs and may resolve resources.
		tracker.setDiscarding(true)
	}
	handlerErr := r.ScopeErrorHandler(c, err)
	tracker.setDiscarding(false)

	if handlerErr != nil {
		r.writeDefaultError(c, handlerErr)
	}
}

// writeDefaultError renders an error with the router's default error format.
// When the response has already been committed, all writes are discarded so
// the default exit cannot append an error body or alter the final response.
func (r *Router) writeDefaultError(c *Context, err error) {
	if c.tracker.Committed() {
		c.tracker.setDiscarding(true)
		defer c.tracker.setDiscarding(false)
	}
	r.handleError(c, err)
}
