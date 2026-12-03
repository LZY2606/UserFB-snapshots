// Copyright 2013 Julien Schmidt. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be found
// in the LICENSE file.

package httprouter

import (
	"net/http"
	"strings"
	"sync"
)

// generation is an immutable, self-contained routing configuration: the
// method keyed trie maps, the parameter slice pool and the cached
// server-wide Allow header value.
//
// A generation is built once and never mutated afterwards (except for
// Router.Handle, which mutates the active generation under the router's
// write lock and, like the original Router.Handle, must not be called while
// requests are being served). Router.ReplaceRoutes always installs a fully
// built generation in a single pointer swap. In-flight requests keep
// referencing their snapshotted generation, so an online replacement can
// never affect them: handler, params, trailing-slash/case-insensitive
// redirects and OPTIONS/Allow answers are all derived from one fixed
// generation.
type generation struct {
	trees map[string]*node

	paramsPool sync.Pool
	maxParams  uint16

	// Cached value of global (*) allowed methods
	globalAllowed string
}

func newGeneration() *generation {
	return &generation{trees: make(map[string]*node)}
}

// emptyGeneration is the shared, never mutated generation used by routers
// that have no routes installed yet, so serving such a router allocates
// nothing per request.
var emptyGeneration = newGeneration()

func (g *generation) getParams() *Params {
	ps, _ := g.paramsPool.Get().(*Params)
	*ps = (*ps)[0:0] // reset slice
	return ps
}

func (g *generation) putParams(ps *Params) {
	if ps != nil {
		g.paramsPool.Put(ps)
	}
}

func (g *generation) saveMatchedRoutePath(path string, handle Handle) Handle {
	return func(w http.ResponseWriter, req *http.Request, ps Params) {
		if ps == nil {
			psp := g.getParams()
			ps = (*psp)[0:1]
			ps[0] = Param{Key: MatchedRoutePathParam, Value: path}
			handle(w, req, ps)
			g.putParams(psp)
		} else {
			ps = append(ps, Param{Key: MatchedRoutePathParam, Value: path})
			handle(w, req, ps)
		}
	}
}

// addRoute inserts one route into the generation. It mirrors the original
// Router.Handle bookkeeping; node.addRoute still panics on conflicts, which
// the incremental Router.Handle relies on and which ReplaceRoutes converts
// into a batch error.
func (g *generation) addRoute(saveMatchedRoutePath bool, method, path string, handle Handle) {
	varsCount := uint16(0)

	if saveMatchedRoutePath {
		varsCount++
		handle = g.saveMatchedRoutePath(path, handle)
	}

	if g.trees == nil {
		g.trees = make(map[string]*node)
	}

	root := g.trees[method]
	if root == nil {
		root = new(node)
		g.trees[method] = root
	}

	root.addRoute(path, handle)

	// Update maxParams
	if paramsCount := countParams(path); paramsCount+varsCount > g.maxParams {
		g.maxParams = paramsCount + varsCount
	}

	// Lazy-init paramsPool alloc func
	if g.paramsPool.New == nil && g.maxParams > 0 {
		g.paramsPool.New = func() interface{} {
			ps := make(Params, 0, g.maxParams)
			return &ps
		}
	}
}

// lookup allows the manual lookup of a method + path combo.
// If the path was found, it returns the handle function and the path
// parameter values. Otherwise the third return value indicates whether a
// redirection to the same path with an extra / without the trailing slash
// should be performed.
func (g *generation) lookup(method, path string) (Handle, Params, bool) {
	if root := g.trees[method]; root != nil {
		handle, ps, tsr := root.getValue(path, g.getParams)
		if handle == nil {
			g.putParams(ps)
			return nil, nil, tsr
		}
		if ps == nil {
			return handle, nil, tsr
		}
		return handle, *ps, tsr
	}
	return nil, nil, false
}

func (g *generation) allowed(handleOPTIONS bool, path, reqMethod string) (allow string) {
	allowed := make([]string, 0, 9)

	if path == "*" { // server-wide
		// empty method is used for internal calls to refresh the cache
		if reqMethod == "" {
			for method := range g.trees {
				if method == http.MethodOptions {
					continue
				}
				// Add request method to list of allowed methods
				allowed = append(allowed, method)
			}
		} else {
			return g.globalAllowed
		}
	} else { // specific path
		for method := range g.trees {
			// Skip the requested method - we already tried this one
			if method == reqMethod || method == http.MethodOptions {
				continue
			}

			handle, _, _ := g.trees[method].getValue(path, nil)
			if handle != nil {
				// Add request method to list of allowed methods
				allowed = append(allowed, method)
			}
		}
	}

	if len(allowed) > 0 {
		// Add request method to list of allowed methods
		if handleOPTIONS {
			allowed = append(allowed, http.MethodOptions)
		}

		// Sort allowed methods.
		// sort.Strings(allowed) unfortunately causes unnecessary allocations
		// due to allowed being moved to the heap and interface conversion
		for i, l := 1, len(allowed); i < l; i++ {
			for j := i; j > 0 && allowed[j] < allowed[j-1]; j-- {
				allowed[j], allowed[j-1] = allowed[j-1], allowed[j]
			}
		}

		// return as comma separated list
		return strings.Join(allowed, ", ")
	}

	return allow
}

// serveHTTP dispatches a request entirely against this generation.
func (g *generation) serveHTTP(r *Router, w http.ResponseWriter, req *http.Request) {
	path := req.URL.Path

	if root := g.trees[req.Method]; root != nil {
		if handle, ps, tsr := root.getValue(path, g.getParams); handle != nil {
			if ps != nil {
				handle(w, req, *ps)
				g.putParams(ps)
			} else {
				handle(w, req, nil)
			}
			return
		} else if req.Method != http.MethodConnect && path != "/" {
			// Moved Permanently, request with GET method
			code := http.StatusMovedPermanently
			if req.Method != http.MethodGet {
				// Permanent Redirect, request with same method
				code = http.StatusPermanentRedirect
			}

			if tsr && r.RedirectTrailingSlash {
				if len(path) > 1 && path[len(path)-1] == '/' {
					req.URL.Path = path[:len(path)-1]
				} else {
					req.URL.Path = path + "/"
				}
				http.Redirect(w, req, req.URL.String(), code)
				return
			}

			// Try to fix the request path
			if r.RedirectFixedPath {
				fixedPath, found := root.findCaseInsensitivePath(
					CleanPath(path),
					r.RedirectTrailingSlash,
				)
				if found {
					req.URL.Path = fixedPath
					http.Redirect(w, req, req.URL.String(), code)
					return
				}
			}
		}
	}

	if req.Method == http.MethodOptions && r.HandleOPTIONS {
		// Handle OPTIONS requests
		if allow := g.allowed(r.HandleOPTIONS, path, http.MethodOptions); allow != "" {
			w.Header().Set("Allow", allow)
			if r.GlobalOPTIONS != nil {
				r.GlobalOPTIONS.ServeHTTP(w, req)
			}
			return
		}
	} else if r.HandleMethodNotAllowed { // Handle 405
		if allow := g.allowed(r.HandleOPTIONS, path, req.Method); allow != "" {
			w.Header().Set("Allow", allow)
			if r.MethodNotAllowed != nil {
				r.MethodNotAllowed.ServeHTTP(w, req)
			} else {
				http.Error(w,
					http.StatusText(http.StatusMethodNotAllowed),
					http.StatusMethodNotAllowed,
				)
			}
			return
		}
	}

	// Handle 404
	if r.NotFound != nil {
		r.NotFound.ServeHTTP(w, req)
	} else {
		http.NotFound(w, req)
	}
}
