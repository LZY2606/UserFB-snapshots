<div align="center">

![Flow](https://raw.githubusercontent.com/alexedwards/flow/assets/flow-sm.png)
        
[![Go Reference](https://pkg.go.dev/badge/github.com/alexedwards/flow.svg)](https://pkg.go.dev/github.com/alexedwards/flow) [![MIT](https://img.shields.io/github/license/alexedwards/flow)](https://img.shields.io/github/license/alexedwards/flow) ![Code size](https://img.shields.io/github/languages/code-size/alexedwards/flow)

A delightfully tiny but powerful HTTP router for Go web applications
</div>

---

Flow packs in a bunch of features that you'll probably like:

* Use **named parameters**, **wildcards** and (optionally) **regexp patterns** in your routes.
* Create route **groups which use different middleware** (a bit like chi).
* **Customizable handlers** for `404 Not Found` and `405 Method Not Allowed` responses.
* **Automatic handling** of `OPTIONS` and `HEAD` requests.
* Works with `http.Handler`, `http.HandlerFunc`, and standard Go middleware.
* Zero dependencies.
* Tiny, readable, codebase (~160 lines of code).

---

### Project status

This package has reached a **stable** status. It is actively maintained with ongoing bug fixes and essential updates, and significant alterations to the API or behavior are not expected.

---

### Installation

```
$ go get github.com/alexedwards/flow@latest
```

### Basic example

```go
package main

import (
    "fmt"
    "log"
    "net/http"

    "github.com/alexedwards/flow"
)

func main() {
    // Initialize a new router.
    mux := flow.New()

    // Add a `GET /greet/:name` route. The : character is used to denote a 
    // named parameter in the URL path, which acts like a 'wildcard'.
    mux.HandleFunc("/greet/:name", greet, "GET")

    err := http.ListenAndServe(":2323", mux)
    log.Fatal(err)
}

func greet(w http.ResponseWriter, r *http.Request) {
    // Retrieve the value of the named parameter from the request.
    name := r.PathValue("name")

    fmt.Fprintf(w, "Hello %s", name)
}
```

### Kitchen-sink example

```go
mux := flow.New()

// The Use() method can be used to register middleware. Middleware declared at
// the top level will be used on all routes (including error handlers and OPTIONS
// responses).
mux.Use(exampleMiddleware1)

// Routes can use multiple HTTP methods.
mux.HandleFunc("/profile/:name", exampleHandlerFunc1, "GET", "POST")

// Optionally, regular expressions can be used to enforce a specific pattern
// for a named parameter.
mux.HandleFunc("/profile/:name/:age|^[0-9]{1,3}$", exampleHandlerFunc2, "GET")

// The wildcard ... can be used to match the remainder of a request path.
// Notice that HTTP methods are also optional (if not provided, all HTTP
// methods will match the route). The value of the wildcard can be retrieved 
// by calling r.PathValue("...").
mux.Handle("/static/...", exampleHandler)

// You can create route 'groups'.
mux.Group(func(mux *flow.Mux) {
    // Middleware declared within the group will only be used on the routes
    // in the group.
    mux.Use(exampleMiddleware2)

    mux.HandleFunc("/admin", exampleHandlerFunc3, "GET")

    // Groups can be nested.
    mux.Group(func(mux *flow.Mux) {
        mux.Use(exampleMiddleware3)

        mux.HandleFunc("/admin/passwords", exampleHandlerFunc4, "GET")
    })
})
```

### Tentative routing

Sometimes a single path can be handled by more than one handler depending on
the request (for example, different handlers for different `Content-Type`
values). `HandleTentative` registers a handler that may **decline** the
request by returning the `flow.Decline` sentinel, in which case Flow tries the
next matching route. If every candidate declines, the request falls through to
the regular `NotFound` handler. `Decline` is not an error; returning any other
error terminates the request with a `500 Internal Server Error`.

Handlers registered with `Handle` / `HandleFunc` keep their existing
first-match-wins behavior and always take precedence — only routes registered
with `HandleTentative` participate in tentative routing.

```go
mux := flow.New()

mux.HandleTentative("/ingest", func(w http.ResponseWriter, r *http.Request) error {
    if r.Header.Get("Content-Type") != "application/json" {
        return flow.Decline // let the next candidate try
    }

    body, err := io.ReadAll(r.Body)
    if err != nil {
        return err
    }

    w.Header().Set("Content-Type", "application/json")
    w.Write([]byte(`{"received":` + string(body) + `}`))
    return nil // accept the request
}, "POST")

mux.HandleTentative("/ingest", func(w http.ResponseWriter, r *http.Request) error {
    if r.Header.Get("Content-Type") != "text/plain" {
        return flow.Decline
    }
    // ... handle plain text
    return nil
}, "POST")
```

Because a tentative handler may read the request body or write a response and
then decline, Flow treats the body and the response as part of the same
attempt:

* The request body is buffered once and **replayed from the beginning** for
  every candidate, so each one reads the identical body even if a previous
  candidate only partially read it.
* Everything a candidate writes (status, headers and body) is **staged** and
  only committed when that candidate accepts; on `Decline` it is discarded and
  cannot leak into the next candidate's response.
* Each buffer (the replayed body, and one staged response per candidate) stays
  in memory up to `Mux.TentativeMemoryLimit` (default 32 KiB) and then spills
  to its own temporary file up to `Mux.TentativeTempFileLimit` (default 1 MiB),
  so the hard cap per buffer is the sum of the two. Exceeding it fails the
  attempt and returns a `500` rather than trying further candidates, and every
  temporary file is always removed.
* Irreversible actions are refused during a tentative attempt: the staged
  writer does not implement `http.Flusher` (so `Flush` returns
  `http.ErrNotSupported`) and `Hijack` returns an error without taking over
  the connection. Propagating that error ends the request with a `500`;
  returning `Decline` instead lets the next candidate still run.
* Path parameters and middleware/request context are isolated per candidate
  (each gets its own request clone), while cancellation of the original
  request still propagates.

### Notes

* Conflicting routes are permitted (e.g. `/posts/:id` and `posts/new`). Routes are matched in the order that they are declared.
* Trailing slashes are significant (`/profile/:id` and `/profile/:id/` are not the same).
* An `Allow` header is automatically set for all `OPTIONS` and `405 Method Not Allowed` responses (including when using custom handlers). 
* Once the `flow.Mux` type is being used by your server, it is *not safe* to add more middleware or routes concurrently.
* Middleware must be declared *before* a route in order to be used by that route. Any middleware declared after a route won't act on that route. For example:

```go
mux := flow.New()
mux.Use(middleware1)
mux.HandleFunc("/foo", ...) // This route will use middleware1 only.
mux.Use(middleware2)
mux.HandleFunc("/bar", ...) // This route will use both middleware1 and middleware2.
```

### Performance

Flow is designed for code simplicity and readability, rather than performance, but the [independent benchmarks here](https://web-frameworks-benchmark.netlify.app/compare?f=flow,nethttp,chi,gorilla-mux,httprouter,nethttp) suggest that it performs similar to other popular Go routers like `http.ServeMux`, `chi`, `httprouter` and Gorilla `mux`.

### Thanks

The pattern matching logic for Flow was heavily inspired by [matryer/way](https://github.com/matryer/way).
