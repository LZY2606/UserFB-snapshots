// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing

import (
	"errors"
)

// ScopeFactory builds a request-scoped resource lazily for the given context.
// The returned release function is optional: a nil release means the resource
// needs no explicit cleanup. The release is invoked once when the request ends,
// in the reverse order of successful construction.
type ScopeFactory func(*Context) (resource interface{}, release func() error, err error)

// Errors returned by Context.Resolve. They are sentinel values and are meant to
// be inspected with errors.Is.
var (
	// ErrDependencyMissing is returned when no factory is registered for the requested name.
	ErrDependencyMissing = errors.New("routing: scoped dependency is not registered")
	// ErrDependencyCycle is returned when resolving a name would re-enter a name
	// that is already being constructed within the same resolution chain.
	ErrDependencyCycle = errors.New("routing: cyclic scoped dependency detected")
	// ErrDependencyClosed is returned when the requested name has already been
	// released because the request scope is shutting down.
	ErrDependencyClosed = errors.New("routing: scoped dependency has already been released")
)

// scopedResource keeps a successfully constructed resource together with its
// optional release function.
type scopedResource struct {
	value   interface{}
	release func() error
}

// RegisterScoped registers a named request-scoped resource factory.
// Factories must be registered before the router starts serving requests.
// An empty name, a duplicate name or a nil factory is rejected with an error.
func (r *Router) RegisterScoped(name string, factory ScopeFactory) error {
	if name == "" {
		return errors.New("routing: scoped resource name must not be empty")
	}
	if factory == nil {
		return errors.New("routing: scoped resource factory must not be nil")
	}
	if r.scopeFactories == nil {
		r.scopeFactories = make(map[string]ScopeFactory)
	}
	if _, ok := r.scopeFactories[name]; ok {
		return errors.New("routing: scoped resource \"" + name + "\" is already registered")
	}
	r.scopeFactories[name] = factory
	return nil
}

// Resolve returns the request-scoped resource registered under the given name,
// constructing it lazily on first use within the current request. A resource
// constructed successfully is shared for the rest of the request and released
// exactly once when the outermost ServeHTTP call returns.
//
// A factory may itself resolve other names. Resolution is synchronous and is
// only intended for use within the serving goroutine of the request.
//
// It returns ErrDependencyMissing for an unknown name, ErrDependencyCycle for
// a cyclic resolution chain, and ErrDependencyClosed for a name whose resource
// has already been released. A failed construction is not cached, so a later
// Resolve of the same name retries the factory.
func (c *Context) Resolve(name string) (interface{}, error) {
	if c.scopeClosed == nil {
		c.scopeClosed = make(map[string]bool)
	}
	if c.scopeClosed[name] {
		return nil, ErrDependencyClosed
	}
	if resource, ok := c.scopeResources[name]; ok {
		return resource.value, nil
	}
	if c.router == nil {
		return nil, ErrDependencyMissing
	}
	factory, ok := c.router.scopeFactories[name]
	if !ok {
		return nil, ErrDependencyMissing
	}
	for _, pending := range c.scopeResolving {
		if pending == name {
			return nil, ErrDependencyCycle
		}
	}

	c.scopeResolving = append(c.scopeResolving, name)
	value, release, err := factory(c)
	c.scopeResolving = c.scopeResolving[:len(c.scopeResolving)-1]
	if err != nil {
		// Failures are not cached: the next Resolve retries the factory.
		return nil, err
	}

	if c.scopeResources == nil {
		c.scopeResources = make(map[string]*scopedResource)
	}
	c.scopeResources[name] = &scopedResource{value: value, release: release}
	c.scopeOrder = append(c.scopeOrder, name)
	return value, nil
}

// nextScopedResource pops the most recently constructed resource that has not
// been released yet. It returns false when every resource has been released.
// Resources created during error handling are appended to the stack and are
// therefore popped before the resources that were already waiting.
func (c *Context) nextScopedResource() (*scopedResource, bool) {
	if len(c.scopeOrder) == 0 {
		return nil, false
	}
	n := len(c.scopeOrder) - 1
	name := c.scopeOrder[n]
	c.scopeOrder = c.scopeOrder[:n]
	resource := c.scopeResources[name]
	delete(c.scopeResources, name)
	// Mark the name closed before releasing so it cannot be resurrected.
	c.scopeClosed[name] = true
	return resource, true
}
