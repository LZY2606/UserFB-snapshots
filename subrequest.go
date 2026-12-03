package chi

import (
	"bufio"
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"runtime/debug"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
)

const (
	// DefaultSubrequestMaxRequests is the default cap on the total number of
	// subrequests that may be issued from one root request.
	DefaultSubrequestMaxRequests = 32

	// DefaultSubrequestMaxDepth is the default cap on how deeply subrequests
	// may be nested.
	DefaultSubrequestMaxDepth = 8
)

var (
	// ErrSubrequestNotRouted is returned when a subrequest is attempted from
	// a handler that was not routed by chi and therefore has no Router to
	// dispatch the subrequest to.
	ErrSubrequestNotRouted = errors.New("chi: subrequest requires a chi routing context")

	// ErrSubrequestInvalidRequest is returned when the method/path pair cannot
	// be turned into an http.Request.
	ErrSubrequestInvalidRequest = errors.New("chi: invalid subrequest")

	// ErrSubrequestLimitExceeded is returned when the shared subrequest budget
	// (total request count or nesting depth) is exhausted. Use errors.As with
	// *SubrequestLimitError to tell the two limits apart.
	ErrSubrequestLimitExceeded = errors.New("chi: subrequest limit exceeded")

	// ErrSubrequestPanic is returned when a handler or middleware invoked by
	// a subrequest panics. The recovered value and stack are available via
	// errors.As with *SubrequestPanicError.
	ErrSubrequestPanic = errors.New("chi: subrequest handler panicked")

	// ErrSubrequestHijackUnsupported is returned by a subrequest's
	// http.Hijacker implementation.
	ErrSubrequestHijackUnsupported = errors.New("chi: subrequest does not support Hijack")

	// ErrSubrequestPushUnsupported is returned by a subrequest's http.Pusher
	// implementation.
	ErrSubrequestPushUnsupported = errors.New("chi: subrequest does not support Push")
)

// SubrequestOptions configures a single subrequest call.
//
// Requests are self-contained: the child request starts with an empty header
// set, so sensitive headers such as Authorization and Cookie are not
// propagated implicitly. Use CopyHeaders to opt into copying named headers
// from the parent request, and Header to set values explicitly.
//
// The budget fields are only consulted when the call is the root of a
// subrequest tree. Nested calls always share the root's budget, regardless of
// the options they pass.
type SubrequestOptions struct {
	// Header contains headers to set on the child request. These values are
	// applied after CopyHeaders, so they take precedence for the same name.
	Header http.Header

	// CopyHeaders lists the header names copied from the parent request. The
	// comparison is case-insensitive and multi-valued headers are copied
	// verbatim. No headers are copied when this is empty.
	CopyHeaders []string

	// MaxRequests is the maximum number of subrequests allowed in the tree,
	// including the root subrequest. Non-positive values use
	// DefaultSubrequestMaxRequests.
	MaxRequests int

	// MaxDepth is the maximum nesting depth, where the root subrequest has
	// depth 1. Non-positive values use DefaultSubrequestMaxDepth.
	MaxDepth int

	// Body is the optional body of the child request.
	Body io.Reader
}

// SubrequestResponse is the independent response produced by a subrequest. It
// mirrors the status, headers, body and trailers of an HTTP response while
// also exposing the route that served it.
type SubrequestResponse struct {
	// StatusCode is the response status. It is 200 when the handler did not
	// write a status explicitly.
	StatusCode int

	// Header contains the response headers as they were committed by the
	// first WriteHeader or Flush call.
	Header http.Header

	// Trailer contains the response trailers.
	Trailer http.Header

	// Body contains the complete response body.
	Body []byte

	// Chunks contains the body fragments delimited by each Flush call. Bytes
	// written after the final Flush are only available in Body.
	Chunks [][]byte

	// Flushed reports whether the handler called Flush at least once.
	Flushed bool

	// URLParams contains the URL parameters matched for the child request.
	URLParams RouteParams

	// RoutePattern is the routing pattern that served the child request.
	RoutePattern string
}

// Status returns the response status code.
func (r *SubrequestResponse) Status() int {
	if r == nil {
		return 0
	}
	return r.StatusCode
}

// URLParam returns the value of a URL parameter matched for the child request.
func (r *SubrequestResponse) URLParam(key string) string {
	if r == nil {
		return ""
	}
	for i, k := range slices.Backward(r.URLParams.Keys) {
		if k == key {
			return r.URLParams.Values[i]
		}
	}
	return ""
}

// String returns the response body as a string.
func (r *SubrequestResponse) String() string {
	if r == nil {
		return ""
	}
	return string(r.Body)
}

// HTTPResponse converts the subrequest response to a standard *http.Response.
// The returned response owns independent copies of the header and trailer
// maps and the body reader.
func (r *SubrequestResponse) HTTPResponse() *http.Response {
	if r == nil {
		return nil
	}
	header := r.Header.Clone()
	if header == nil {
		header = make(http.Header)
	}
	body := r.Body
	return &http.Response{
		Status:        fmt.Sprintf("%d %s", r.StatusCode, http.StatusText(r.StatusCode)),
		StatusCode:    r.StatusCode,
		Proto:         "HTTP/1.1",
		ProtoMajor:    1,
		ProtoMinor:    1,
		Header:        header,
		Body:          io.NopCloser(bytes.NewReader(body)),
		ContentLength: int64(len(body)),
		Trailer:       r.Trailer.Clone(),
	}
}

// Subrequest dispatches method/path to the Router that routed r, without
// opening a network listener. The target route is served through its normal
// middleware stack, and the caller receives an independent response.
//
// The child request inherits r's context, so cancellation and deadlines
// propagate. It does not inherit r's URL parameters, route pattern or
// response, and it does not mutate r's routing context.
//
// Subrequests may themselves issue subrequests. The total request count and
// nesting depth are bounded by a budget shared by the entire call tree.
func Subrequest(r *http.Request, method, path string, opts *SubrequestOptions) (*SubrequestResponse, error) {
	h, state, depth, err := subrequestTarget(r, opts)
	if err != nil {
		return nil, err
	}
	return dispatchSubrequest(h, r, method, path, opts, state, depth)
}

// Subrequest is the same as Subrequest but dispatches against the router
// method receiver. The request does not need to have been routed by this Mux,
// although when it was routed by chi the budget is shared with that request
// tree.
func (mx *Mux) Subrequest(r *http.Request, method, path string, opts *SubrequestOptions) (*SubrequestResponse, error) {
	if mx == nil {
		return nil, ErrSubrequestNotRouted
	}
	if r == nil {
		return nil, ErrSubrequestInvalidRequest
	}

	var state *subrequestState
	if rctx := RouteContext(r.Context()); rctx != nil {
		state = subrequestStateFor(rctx, opts)
	} else {
		state = newSubrequestState(opts)
	}
	depth := subrequestDepth(r.Context()) + 1
	return dispatchSubrequest(mx, r, method, path, opts, state, depth)
}

func subrequestTarget(r *http.Request, opts *SubrequestOptions) (http.Handler, *subrequestState, int, error) {
	if r == nil {
		return nil, nil, 0, ErrSubrequestInvalidRequest
	}
	rctx := RouteContext(r.Context())
	if rctx == nil || rctx.Routes == nil {
		return nil, nil, 0, ErrSubrequestNotRouted
	}
	h, ok := rctx.Routes.(http.Handler)
	if !ok {
		return nil, nil, 0, ErrSubrequestNotRouted
	}
	if err := r.Context().Err(); err != nil {
		return nil, nil, 0, fmt.Errorf("chi: subrequest: %w", err)
	}
	return h, subrequestStateFor(rctx, opts), subrequestDepth(r.Context()) + 1, nil
}

// subrequestStateMu guards lazy creation of a request's shared budget state.
// All reads and writes of Context.subrequest happen under this mutex so that
// parallel subrequests issued from the same handler are safe.
var subrequestStateMu sync.Mutex

func subrequestStateFor(rctx *Context, opts *SubrequestOptions) *subrequestState {
	subrequestStateMu.Lock()
	defer subrequestStateMu.Unlock()

	if rctx.subrequest == nil {
		rctx.subrequest = &subrequestState{}
		rctx.subrequest.configure(opts)
	}
	return rctx.subrequest
}

func dispatchSubrequest(h http.Handler, parent *http.Request, method, path string, opts *SubrequestOptions, state *subrequestState, depth int) (*SubrequestResponse, error) {
	method = strings.ToUpper(method)
	if _, ok := methodMap[method]; !ok {
		return nil, fmt.Errorf("%w: unsupported method %q", ErrSubrequestInvalidRequest, method)
	}
	if !strings.HasPrefix(path, "/") {
		return nil, fmt.Errorf("%w: path %q must begin with '/'", ErrSubrequestInvalidRequest, path)
	}

	parentCtx := parent.Context()
	if err := parentCtx.Err(); err != nil {
		return nil, fmt.Errorf("chi: subrequest: %w", err)
	}

	// A fresh route context keeps the child's URL parameters and route
	// pattern entirely separate from the parent request.
	rctx := NewRouteContext()
	rctx.Routes = routesFor(h)
	rctx.parentCtx = parentCtx

	ctx := context.WithValue(parentCtx, RouteCtxKey, rctx)
	ctx = context.WithValue(ctx, subrequestDepthKey{}, depth)

	var body io.Reader
	if opts != nil {
		body = opts.Body
	}
	req, err := http.NewRequestWithContext(ctx, method, path, body)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrSubrequestInvalidRequest, err)
	}
	if opts != nil {
		applySubrequestHeaders(req.Header, parent.Header, opts)
	}

	// Take the budget only once the request is known to be well-formed.
	if err := state.acquire(depth); err != nil {
		return nil, err
	}
	rctx.subrequest = state

	w := newSubrequestWriter()

	var (
		panicked  bool
		panicVal  any
		panicStck []byte
	)
	func() {
		defer func() {
			if v := recover(); v != nil {
				panicked = true
				panicVal = v
				panicStck = debug.Stack()
			}
		}()
		h.ServeHTTP(w, req)
	}()

	resp := w.response(rctx, panicked)

	// Cancellation and deadlines beat a nominal handler response: the caller
	// asked for work that is no longer valid once the parent is done.
	if err := parentCtx.Err(); err != nil {
		return resp, fmt.Errorf("chi: subrequest: %w", err)
	}
	if panicked {
		return resp, &SubrequestPanicError{Value: panicVal, Stack: panicStck}
	}
	return resp, nil
}

func routesFor(h http.Handler) Routes {
	if routes, ok := h.(Routes); ok {
		return routes
	}
	return nil
}

func applySubrequestHeaders(dst, src http.Header, opts *SubrequestOptions) {
	for _, name := range opts.CopyHeaders {
		for _, value := range src.Values(name) {
			dst.Add(name, value)
		}
	}
	// Explicit values win over copied ones for the same canonical name.
	for name, values := range opts.Header {
		dst.Del(name)
		for _, value := range values {
			dst.Add(name, value)
		}
	}
}

// SubrequestLimitKind identifies which budget was exhausted.
type SubrequestLimitKind string

const (
	// SubrequestLimitRequests means the cumulative request count was exceeded.
	SubrequestLimitRequests SubrequestLimitKind = "requests"

	// SubrequestLimitDepth means the maximum nesting depth was exceeded.
	SubrequestLimitDepth SubrequestLimitKind = "depth"
)

// SubrequestLimitError describes an exhausted subrequest budget. It unwraps to
// ErrSubrequestLimitExceeded, so errors.Is(err, ErrSubrequestLimitExceeded)
// works for either limit.
type SubrequestLimitError struct {
	Kind  SubrequestLimitKind
	Limit int
	Depth int
}

func (e *SubrequestLimitError) Error() string {
	if e.Kind == SubrequestLimitDepth {
		return fmt.Sprintf("chi: subrequest depth %d exceeds limit %d", e.Depth, e.Limit)
	}
	return fmt.Sprintf("chi: subrequest count exceeds limit %d", e.Limit)
}

func (e *SubrequestLimitError) Is(target error) bool {
	return target == ErrSubrequestLimitExceeded
}

// SubrequestPanicError reports a recovered panic in a subrequest handler or
// middleware. The response contains whatever was written before the panic;
// if nothing was committed, its status is 500.
type SubrequestPanicError struct {
	Value any
	Stack []byte
}

func (e *SubrequestPanicError) Error() string {
	return fmt.Sprintf("chi: subrequest handler panicked: %v", e.Value)
}

func (e *SubrequestPanicError) Unwrap() error {
	err, _ := e.Value.(error)
	return err
}

func (e *SubrequestPanicError) Is(target error) bool {
	return target == ErrSubrequestPanic
}

type subrequestDepthKey struct{}

func subrequestDepth(ctx context.Context) int {
	depth, _ := ctx.Value(subrequestDepthKey{}).(int)
	return depth
}

type subrequestState struct {
	maxRequests int
	maxDepth    int
	used        atomic.Int64
}

func newSubrequestState(opts *SubrequestOptions) *subrequestState {
	s := &subrequestState{}
	s.configure(opts)
	return s
}

func (s *subrequestState) configure(opts *SubrequestOptions) {
	s.maxRequests = DefaultSubrequestMaxRequests
	s.maxDepth = DefaultSubrequestMaxDepth
	if opts != nil {
		if opts.MaxRequests > 0 {
			s.maxRequests = opts.MaxRequests
		}
		if opts.MaxDepth > 0 {
			s.maxDepth = opts.MaxDepth
		}
	}
}

func (s *subrequestState) acquire(depth int) error {
	if depth > s.maxDepth {
		return &SubrequestLimitError{Kind: SubrequestLimitDepth, Limit: s.maxDepth, Depth: depth}
	}
	for {
		used := s.used.Load()
		if used >= int64(s.maxRequests) {
			return &SubrequestLimitError{Kind: SubrequestLimitRequests, Limit: s.maxRequests, Depth: depth}
		}
		if s.used.CompareAndSwap(used, used+1) {
			return nil
		}
	}
}

// subrequestWriter is an in-process http.ResponseWriter. It buffers the body
// and honors the commit semantics of the net/http server: the first
// WriteHeader or Flush freezes the status and headers, later WriteHeader calls
// are ignored, and each Flush records a stream chunk.
type subrequestWriter struct {
	header          http.Header
	committedHeader http.Header
	status          int
	wroteHeader     bool
	body            bytes.Buffer
	pending         []byte
	chunks          [][]byte
	flushed         bool
}

func newSubrequestWriter() *subrequestWriter {
	return &subrequestWriter{header: make(http.Header)}
}

func (w *subrequestWriter) Header() http.Header {
	return w.header
}

func (w *subrequestWriter) WriteHeader(code int) {
	// 1xx responses are informational and do not commit the final response.
	if code >= 100 && code <= 199 && code != http.StatusSwitchingProtocols {
		return
	}
	if w.wroteHeader {
		return
	}
	w.status = code
	w.wroteHeader = true
	w.committedHeader = w.header.Clone()
}

func (w *subrequestWriter) Write(p []byte) (int, error) {
	w.maybeWriteHeader()
	n, err := w.body.Write(p)
	w.pending = append(w.pending, p...)
	return n, err
}

func (w *subrequestWriter) maybeWriteHeader() {
	if !w.wroteHeader {
		w.WriteHeader(http.StatusOK)
	}
}

func (w *subrequestWriter) flush() {
	w.maybeWriteHeader()
	w.chunks = append(w.chunks, slices.Clone(w.pending))
	w.pending = w.pending[:0]
	w.flushed = true
}

var (
	_ http.ResponseWriter = (*subrequestWriter)(nil)
	_ http.Flusher        = (*subrequestWriter)(nil)
	_ http.Hijacker       = (*subrequestWriter)(nil)
	_ http.Pusher         = (*subrequestWriter)(nil)
)

// Flush commits the status and headers, and records a chunk with the bytes
// written since the previous Flush.
func (w *subrequestWriter) Flush() {
	w.flush()
}

// Hijack is not available for in-process subrequests.
func (w *subrequestWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	return nil, nil, ErrSubrequestHijackUnsupported
}

// Push is not available for in-process subrequests.
func (w *subrequestWriter) Push(string, *http.PushOptions) error {
	return ErrSubrequestPushUnsupported
}

func (w *subrequestWriter) response(rctx *Context, panicked bool) *SubrequestResponse {
	if !w.wroteHeader {
		if panicked {
			w.WriteHeader(http.StatusInternalServerError)
		} else {
			w.WriteHeader(http.StatusOK)
		}
	}

	header := w.committedHeader.Clone()
	if header == nil {
		header = make(http.Header)
	}

	// Collect trailers from both the declared Trailer names and the
	// http.TrailerPrefix convention. Values live in the handler's header map,
	// which remains writable after commit.
	trailer := make(http.Header)
	for _, declaration := range w.header.Values("Trailer") {
		for _, name := range strings.Split(declaration, ",") {
			name = http.CanonicalHeaderKey(strings.TrimSpace(name))
			if name == "" {
				continue
			}
			for _, value := range w.header.Values(name) {
				trailer.Add(name, value)
			}
			// A declared trailer is not a response header, even if the value
			// was set before the status was committed.
			delete(header, name)
		}
	}
	for name, values := range w.header {
		if !strings.HasPrefix(name, http.TrailerPrefix) {
			continue
		}
		trailerName := http.CanonicalHeaderKey(strings.TrimPrefix(name, http.TrailerPrefix))
		for _, value := range values {
			trailer.Add(trailerName, value)
		}
		delete(header, name)
		delete(header, trailerName)
	}

	return &SubrequestResponse{
		StatusCode:   w.status,
		Header:       header,
		Trailer:      trailer,
		Body:         slices.Clone(w.body.Bytes()),
		Chunks:       slices.Clone(w.chunks),
		Flushed:      w.flushed,
		URLParams:    RouteParams{Keys: slices.Clone(rctx.URLParams.Keys), Values: slices.Clone(rctx.URLParams.Values)},
		RoutePattern: rctx.RoutePattern(),
	}
}
