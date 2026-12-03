# nosurf

[![Build Status](https://travis-ci.org/justinas/nosurf.svg?branch=master)](https://travis-ci.org/justinas/nosurf)
[![GoDoc](http://godoc.org/github.com/justinas/nosurf?status.png)](http://godoc.org/github.com/justinas/nosurf)

`nosurf` is an HTTP package for Go
that helps you prevent Cross-Site Request Forgery attacks.
It acts like a middleware and therefore 
is compatible with basically any Go HTTP application.

### Why?
Even though CSRF is a prominent vulnerability,
Go's web-related package infrastructure mostly consists of
micro-frameworks that neither do implement CSRF checks,
nor should they.

`nosurf` solves this problem by providing a `CSRFHandler`
that wraps your `http.Handler` and checks for CSRF attacks
on every non-safe (non-GET/HEAD/OPTIONS/TRACE) method.

`nosurf` requires Go 1.1 or later.

### Features

* Supports any `http.Handler` (frameworks, your own handlers, etc.)
and acts like one itself.
* Allows exempting specific endpoints from CSRF checks by
an exact URL, a glob, or a regular expression.
* Allows specifying your own failure handler. 
Want to present the hacker with an ASCII middle finger
instead of the plain old `HTTP 400`? No problem.
* Uses masked tokens to mitigate the BREACH attack.
* Has no dependencies outside the Go standard library.

### Example
```go
package main

import (
	"fmt"
	"github.com/justinas/nosurf"
	"html/template"
	"net/http"
)

var templateString string = `
<!doctype html>
<html>
<body>
{{ if .name }}
<p>Your name: {{ .name }}</p>
{{ end }}
<form action="/" method="POST">
<input type="text" name="name">

<!-- Try removing this or changing its value
     and see what happens -->
<input type="hidden" name="csrf_token" value="{{ .token }}">
<input type="submit" value="Send">
</form>
</body>
</html>
`
var templ = template.Must(template.New("t1").Parse(templateString))

func myFunc(w http.ResponseWriter, r *http.Request) {
	context := make(map[string]string)
	context["token"] = nosurf.Token(r)
	if r.Method == "POST" {
		context["name"] = r.FormValue("name")
	}
	
	templ.Execute(w, context)
}

func main() {
	myHandler := http.HandlerFunc(myFunc)
	fmt.Println("Listening on http://127.0.0.1:8000/")
	http.ListenAndServe(":8000", nosurf.New(myHandler))
}
```

### Manual token verification
In some cases the CSRF token may be send through a non standard way,
e.g. a body or request is a JSON encoded message with one of the fields
being a token.

In such case the handler(path) should be excluded from an automatic
verification by using one of the exemption methods:

```go
	func (h *CSRFHandler) ExemptFunc(fn func(r *http.Request) bool)
	func (h *CSRFHandler) ExemptGlob(pattern string)
	func (h *CSRFHandler) ExemptGlobs(patterns ...string)
	func (h *CSRFHandler) ExemptPath(path string)
	func (h *CSRFHandler) ExemptPaths(paths ...string)
	func (h *CSRFHandler) ExemptRegexp(re interface{})
	func (h *CSRFHandler) ExemptRegexps(res ...interface{})
```

Later on, the token **must** be verified by manually getting the token from the cookie
and providing the token sent in body through: `VerifyToken(tkn, tkn2 string) bool`.

Example:
```go
func HandleJson(w http.ResponseWriter, r *http.Request) {
	d := struct{
		X,Y int
		Tkn string
	}{}
	json.Unmarshal(ioutil.ReadAll(r.Body), &d)
	if !nosurf.VerifyToken(nosurf.Token(r), d.Tkn) {
		http.Errorf(w, "CSRF token incorrect", http.StatusBadRequest)
		return
	}
	// do smth cool
}
```

### Streaming multipart uploads

By default nosurf extracts the CSRF token with `Request.PostFormValue`,
which parses the whole `multipart/form-data` body (buffering parts in memory
and spilling the rest to temporary files) before your handler runs. That is
fine for ordinary forms, but on an attachment-upload page it prevents your
handler from streaming files with `Request.MultipartReader`.

For such pages you can explicitly opt into **streaming multipart token
extraction** with `CSRFHandler.EnableStreamingMultipartToken`:

```go
csrf := nosurf.New(uploadHandler)
csrf.EnableStreamingMultipartToken(nosurf.MultipartTokenLimits{
    TempDir:          "",            // defaults to os.TempDir()
    MaxMemoryBytes:   1 << 20,       // first 1 MiB of scanned prefix stays in RAM
    MaxTempFileBytes: 16 << 20,      // spilled prefix is capped at 16 MiB on disk
    MaxScanBytes:     17 << 20,      // total body bytes the scan may consume
    MaxTokenValueBytes: 4 << 10,     // max token field size
})
```

The mode works as follows:

* If the request carries an `X-CSRF-Token` header, its value is used and the
  request body is **never read** — prefer sending the token via the header
  (e.g. from a meta tag or `fetch`) on upload pages.
* `application/x-www-form-urlencoded` requests and all other non-multipart
  bodies keep using the original `PostFormValue`-based extraction.
* A `multipart/form-data` request without a token header is scanned
  incrementally with `mime/multipart.Reader`. The `csrf_token` field may
  appear after one or more file parts; skipped file parts are drained as a
  stream.
* Every byte consumed during the scan is spooled (memory first, then a
  bounded temporary file). After a successful check `r.Body` is replaced
  with a replay of the **original, unmodified byte stream** — the original
  boundary and all file contents, including parts after the token field —
  and `r.ContentLength` and the `Content-Type` header are unchanged. Your
  handler can therefore call `r.MultipartReader()` and stream the upload
  itself, without any re-encoding of the multipart body.
* If the scan exceeds its budget or spool limits, the boundary is invalid,
  the body is malformed, or the request is canceled, the request is
  rejected with a reason wrapping one of `ErrMultipartScanBudget`,
  `ErrMultipartSpoolLimit`, `ErrMultipartBoundary` or
  `ErrMultipartMalformed` (see `Reason(r)` and `errors.Is`); the business
  handler is not called. Spool files are removed on every failure path and
  after the success handler returns — including when the handler panics.

A complete runnable example (real `multipart.Writer` upload with the token
field after the file, streamed into a temporary file by the handler) lives
in `example_multipart_test.go` as
`ExampleCSRFHandler_EnableStreamingMultipartToken`.

### Contributing

0. Find an issue that bugs you / open a new one.
1. Discuss.
2. Branch off, commit, test.
3. Make a pull request / attach the commits to the issue.
