// Copyright 2013 Julien Schmidt. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be found
// in the LICENSE file.

package httprouter

import (
	"bytes"
	"errors"
	"fmt"
)

// Route is a single route definition for a batch replacement: an HTTP
// method, a path and the handle that should serve it.
type Route struct {
	// Method is the HTTP method the handle is registered for. It must not
	// be empty.
	Method string

	// Path is the routing pattern. It must begin with '/' and may contain
	// ':name' named parameters and a trailing '*name' catch-all.
	Path string

	// Handle is invoked for matching requests. It must not be nil.
	Handle Handle
}

// RouteError describes a single rejected entry of a batch passed to
// Router.ReplaceRoutes.
type RouteError struct {
	// Index is the position of the offending Route in the ReplaceRoutes
	// input slice.
	Index int

	// Route is the offending route definition.
	Route Route

	// Err is the validation or registration error.
	Err error
}

func (e *RouteError) Error() string {
	return fmt.Sprintf("httprouter: route %d (%s %s): %s",
		e.Index, e.Route.Method, e.Route.Path, e.Err)
}

// BatchError is returned by Router.ReplaceRoutes when one or more entries
// of the batch are invalid. The active routing generation is left
// completely untouched in this case: no route of the failed batch becomes
// visible and the previously installed generation keeps serving requests.
type BatchError struct {
	Errors []*RouteError
}

func (e *BatchError) Error() string {
	const maxShown = 5

	var b bytes.Buffer
	fmt.Fprintf(&b, "httprouter: invalid route batch (%d error", len(e.Errors))
	if len(e.Errors) != 1 {
		b.WriteByte('s')
	}
	b.WriteString(")")

	for i, re := range e.Errors {
		if i >= maxShown {
			fmt.Fprintf(&b, "; ... and %d more", len(e.Errors)-maxShown)
			break
		}
		b.WriteString("; ")
		b.WriteString(re.Error())
	}
	return b.String()
}

// AsBatchError reports whether err is a *BatchError and returns it.
func AsBatchError(err error) (*BatchError, bool) {
	be, ok := err.(*BatchError)
	return be, ok
}

// ReplaceRoutes atomically replaces the complete set of routes with the
// given definitions, without restarting the HTTP service.
//
// All entries are validated and built into a brand new generation first:
// empty methods, paths not beginning with '/', nil handles, duplicate
// method/path entries and tree conflicts (e.g. a static segment clashing
// with a ':param' or '*catch-all' segment) are collected and returned
// together as a *BatchError. Only if the whole batch is valid does the new
// generation go live in a single pointer swap. A failed batch never changes
// the currently served routes.
//
// Requests already in flight keep running against the generation they
// started on, including its handlers, Params and redirect/Allow logic; only
// requests arriving after the swap see the new generation. Old generations
// are garbage collected once no request references them, so repeated
// replacements do not accumulate stale trees.
//
// Passing an empty (or nil) slice installs an empty generation and clears
// all routes. The incremental Router.Handle API keeps working and is
// unaffected by replacements.
func (r *Router) ReplaceRoutes(routes []Route) error {
	// These options only influence how the new generation is built. Like the
	// existing lock-free reads of the routing options in ServeHTTP, they are
	// expected to be configured before the router starts serving requests.
	saveMatchedRoutePath := r.SaveMatchedRoutePath
	handleOPTIONS := r.HandleOPTIONS

	// Build and validate the replacement entirely off the lock so that
	// serving requests are only blocked for the final pointer swap. The
	// generation under construction is local and never published on error.
	gen := newGeneration()
	var batchErrs []*RouteError

	// Exact (method, path) duplicates have to be tracked explicitly: the
	// tree itself only rejects a second handle on the same leaf, which also
	// covers duplicates, but keeping the index here yields precise errors.
	seen := make(map[[2]string]int, len(routes))

	// A structural conflict leaves the trie in an inconsistent intermediate
	// state, so after the first one no further routes are inserted; basic
	// validation and duplicate detection still run for every remaining
	// entry, allowing all input-level problems to be reported at once.
	treeBroken := false

	for i, route := range routes {
		if route.Method == "" {
			batchErrs = append(batchErrs, &RouteError{
				Index: i, Route: route,
				Err: errors.New("method must not be empty"),
			})
			continue
		}
		if len(route.Path) < 1 || route.Path[0] != '/' {
			batchErrs = append(batchErrs, &RouteError{
				Index: i, Route: route,
				Err: errors.New("path must begin with '/' in path '" + route.Path + "'"),
			})
			continue
		}
		if route.Handle == nil {
			batchErrs = append(batchErrs, &RouteError{
				Index: i, Route: route,
				Err: errors.New("handle must not be nil"),
			})
			continue
		}

		key := [2]string{route.Method, route.Path}
		if first, ok := seen[key]; ok {
			batchErrs = append(batchErrs, &RouteError{
				Index: i, Route: route,
				Err: fmt.Errorf("duplicate route %s %s, already defined at index %d",
					route.Method, route.Path, first),
			})
			continue
		}
		seen[key] = i

		if treeBroken {
			continue
		}

		// Tree conflicts (wildcard clashes, catch-all placement, same leaf
		// registered twice) still surface as panics from node.addRoute; turn
		// them into batch errors. The partially built generation is discarded
		// wholesale on failure, so its inconsistent intermediate state never
		// escapes.
		if err := safeAddRoute(gen, saveMatchedRoutePath, route); err != nil {
			batchErrs = append(batchErrs, &RouteError{Index: i, Route: route, Err: err})
			treeBroken = true
		}
	}

	if len(batchErrs) > 0 {
		// gen is abandoned and becomes garbage once this method returns; the
		// currently installed generation is not touched.
		return &BatchError{Errors: batchErrs}
	}

	gen.globalAllowed = gen.allowed(handleOPTIONS, "*", "")

	// Publish the fully built generation in a single swap. In-flight requests
	// hold their own snapshot of the previous generation and are unaffected.
	r.mu.Lock()
	r.current = gen
	r.mu.Unlock()
	return nil
}

// safeAddRoute runs generation.addRoute while converting its panics into
// errors, so one bad route cannot abort validation of the remaining batch.
func safeAddRoute(gen *generation, saveMatchedRoutePath bool, route Route) (err error) {
	defer func() {
		if rec := recover(); rec != nil {
			if e, ok := rec.(error); ok {
				err = e
			} else {
				err = fmt.Errorf("%v", rec)
			}
		}
	}()
	gen.addRoute(saveMatchedRoutePath, route.Method, route.Path, route.Handle)
	return nil
}
