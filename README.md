Gzip Handler
============

This is a tiny Go package which wraps HTTP handlers to transparently gzip the
response body, for clients which support it. Although it's usually simpler to
leave that to a reverse proxy (like nginx or Varnish), this package is useful
when that's undesirable.

## Install
```bash
go get -u github.com/NYTimes/gziphandler
```

## Usage

Call `GzipHandler` with any handler (an object which implements the
`http.Handler` interface), and it'll return a new handler which gzips the
response. For example:

```go
package main

import (
	"io"
	"net/http"
	"github.com/NYTimes/gziphandler"
)

func main() {
	withoutGz := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain")
		io.WriteString(w, "Hello, World")
	})

	withGz := gziphandler.GzipHandler(withoutGz)

	http.Handle("/", withGz)
	http.ListenAndServe("0.0.0.0:8000", nil)
}
```


## Buffering and flushing contract

The response writer has a single, stable encoding decision:

* Responses that are written normally are buffered until the response is
  known to be compressible (an empty `Content-Encoding`, an acceptable
  `Content-Type`, and a size at or above `MinSize`). A response that ends
  below `MinSize` is sent verbatim, without gzip.
* Calling `Flush` is an explicit commit point: the buffered bytes are sent
  immediately and the encoding is decided at that moment from the current
  `Content-Type`, the request's `Accept-Encoding` and any existing
  `Content-Encoding`. The decision is locked for the rest of the response;
  later writes — no matter their size — never switch between plain and
  gzip. `Flush` also commits the final response headers when no body byte
  has been written yet.
* Informational `1xx` statuses (such as `103 Early Hints`) are forwarded
  immediately as informational responses; they are never treated as the
  final status and never create a gzip stream.
* `HEAD` requests and `204`/`304` responses are never compressed and never
  emit a gzip stream or footer.
* The pooled `gzip.Writer` is always returned to the pool when `Close`
  runs, including after a write/flush/close failure; the next request
  reuses a `Reset` writer with no leftover error state.

See `gzip_contract_test.go` for tests that record header/byte/flush commit
order with a custom `http.ResponseWriter` and verify multi-flush entities
with `gzip.Reader`.

## Documentation

The docs can be found at [godoc.org][docs], as usual.


## License

[Apache 2.0][license].




[docs]:     https://godoc.org/github.com/NYTimes/gziphandler
[license]:  https://github.com/NYTimes/gziphandler/blob/master/LICENSE
