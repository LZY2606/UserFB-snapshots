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
	"net/url"
	"strings"
	"sync/atomic"
)

// Default limits applied to a subrequest call tree when no explicit budget is
// configured through WithSubRequestBudget. They cap, respectively, the total
// number of subrequests dispatched anywhere in the tree and the nesting depth
// of subrequests issuing further subrequests.
const (
	DefaultSubRequestBudget = 64
	DefaultSubRequestDepth  = 8
)

// Sentinel errors describing why a subrequest failed. They are wrapped by
// *SubRequestError, so callers can use errors.Is to identify the failure
// category and errors.As to inspect the budget state.
var (
	// ErrSubRequestInvalid is returned when the method or target of a
	// subrequest cannot be used to build a request.
	ErrSubRequestInvalid = errors.New("chi: invalid subrequest")

	// ErrSubRequestCanceled is returned when the parent request's context
	// is canceled or reaches its deadline before or while the subrequest
	// is being served.
	ErrSubRequestCanceled = errors.New("chi: subrequest canceled")

	// ErrSubRequestBudget is returned when the cumulative number of
	// subrequests in the call tree would exceed the shared budget.
	ErrSubRequestBudget = errors.New("chi: subrequest budget exceeded")

	// ErrSubRequestDepth is returned when dispatching another subrequest
	// would exceed the maximum nesting depth.
	ErrSubRequestDepth = errors.New("chi: subrequest depth limit exceeded")

	// ErrSubRequestPanic wraps a panic raised by the subrequest's handler
	// or middleware chain.
	ErrSubRequestPanic = errors.New("chi: subrequest handler panicked")

	// ErrSubRequestUnsupported is returned when a subrequest handler tries
	// to hijack the connection or push an HTTP/2 resource. Neither
	// operation has a meaning for an in-process subrequest.
	ErrSubRequestUnsupported = errors.New("chi: hijack and push are not supported for in-process subrequests")
)

// SubRequestErrorKind categorizes a SubRequestError.
type SubRequestErrorKind string

const (
	SubRequestInvalid        SubRequestErrorKind = "invalid request"
	SubRequestCanceled       SubRequestErrorKind = "canceled"
	SubRequestBudgetExceeded SubRequestErrorKind = "budget exceeded"
	SubRequestDepthExceeded  SubRequestErrorKind = "depth limit exceeded"
	SubRequestPanic          SubRequestErrorKind = "handler panic"
)

// SubRequestError is the concrete error type returned by SubRequest. It carries
// the failure category together with the budget state observed at the time of
// the failure, so callers can distinguish, for example, an exhausted call-tree
// budget from a canceled parent request.
type SubRequestError struct {
	// Kind classifies the failure.
	Kind SubRequestErrorKind

	// Depth is the nesting level the failing subrequest would have run at
	// (the external request sits at depth 0).
	Depth int

	// Requests is the cumulative number of subrequests dispatched (or
	// attempted, once the budget had to be reserved) across the whole call
	// tree at the time of the failure.
	Requests int

	// MaxRequests and MaxDepth record the limits of the active budget.
	MaxRequests int
	MaxDepth    int

	// Panic holds the recovered value when Kind is SubRequestPanic.
	Panic any

	cause error
}

func (e *SubRequestError) Error() string {
	var b strings.Builder
	fmt.Fprintf(&b, "chi: subrequest %s", e.Kind)
	if e.Kind == SubRequestBudgetExceeded {
		fmt.Fprintf(&b, " (%d/%d requests used)", e.Requests, e.MaxRequests)
	} else if e.Kind == SubRequestDepthExceeded {
		fmt.Fprintf(&b, " (depth %d, limit %d)", e.Depth, e.MaxDepth)
	}
	if e.cause != nil {
		fmt.Fprintf(&b, ": %v", e.cause)
	}
	return b.String()
}

// Unwrap exposes both the category sentinel and, when present, the underlying
// cause (for example context.Canceled or the recovered panic value).
func (e *SubRequestError) Unwrap() []error {
	wrapped := []error{e.sentinel()}
	if e.cause != nil && e.cause != e.sentinel() {
		wrapped = append(wrapped, e.cause)
	}
	return wrapped
}

func (e *SubRequestError) sentinel() error {
	switch e.Kind {
	case SubRequestInvalid:
		return ErrSubRequestInvalid
	case SubRequestCanceled:
		return ErrSubRequestCanceled
	case SubRequestBudgetExceeded:
		return ErrSubRequestBudget
	case SubRequestDepthExceeded:
		return ErrSubRequestDepth
	case SubRequestPanic:
		return ErrSubRequestPanic
	default:
		return ErrSubRequestInvalid
	}
}

// SubRequestOptions controls how a subrequest is dispatched.
//
// Headers are never inherited from the parent request implicitly: neither
// Authorization nor Cookie (nor any other header) reaches the subrequest
// unless it is explicitly named in ForwardHeaders or supplied through Header.
type SubRequestOptions struct {
	// Body is the optional request body.
	Body io.Reader

	// ForwardHeaders lists header names whose values are copied from the
	// parent request onto the subrequest. Matching is case-insensitive,
	// following the HTTP header rules. Nothing else is forwarded.
	ForwardHeaders []string

	// Header holds extra headers set on the subrequest in addition to the
	// explicitly forwarded ones.
	Header http.Header
}

// SubRequest dispatches a new in-process request with the given method and
// target through mx and returns its isolated response. No socket is opened and
// no network round-trip takes place: the target is routed through mx and runs
// the full middleware stack of the matched route.
//
// The parent request's context is attached to the subrequest unchanged, so its
// cancellation and deadline propagate automatically. Only the headers named in
// opts are copied; authentication material and cookies are not forwarded by
// default.
//
// The subrequest gets its own routing context, URL parameters, route pattern
// and response state. The parent request and its routing context are never
// mutated, so reading chi.RouteContext after a subrequest returns the parent's
// own state.
//
// Subrequests may issue further subrequests. A shared budget, attached to the
// request context, caps the cumulative number of calls and the nesting depth
// of the whole call tree; failures are returned as *SubRequestError.
func (mx *Mux) SubRequest(parent *http.Request, method, target string, opts SubRequestOptions) (*SubResponse, error) {
	return mx.dispatchSubRequest(parent, method, target, opts)
}

// SubRequest dispatches a subrequest through the router that is currently
// serving parent, as found on parent's chi routing context. To target a
// different router, keep a handle on it and call its SubRequest method.
func SubRequest(parent *http.Request, method, target string, opts SubRequestOptions) (*SubResponse, error) {
	if parent == nil {
		return nil, &SubRequestError{Kind: SubRequestInvalid, cause: errors.New("parent request is nil")}
	}
	rctx := RouteContext(parent.Context())
	if rctx == nil || rctx.Routes == nil {
		return nil, &SubRequestError{
			Kind:  SubRequestInvalid,
			cause: errors.New("parent request is not served by a chi router"),
		}
	}
	mx, ok := rctx.Routes.(*Mux)
	if !ok {
		return nil, &SubRequestError{
			Kind:  SubRequestInvalid,
			cause: fmt.Errorf("chi: routing context holds %T, not *chi.Mux", rctx.Routes),
		}
	}
	return mx.dispatchSubRequest(parent, method, target, opts)
}

// WithSubRequestBudget attaches a fresh subrequest budget to ctx. The budget
// is shared by every subrequest reached from the request carrying ctx,
// including nested and parallel ones: maxRequests caps the cumulative number
// of subrequests in the whole call tree and maxDepth caps the nesting depth.
//
// Non-positive values fall back to DefaultSubRequestBudget and
// DefaultSubRequestDepth. Without an explicit budget, the defaults are applied
// lazily when the first subrequest is dispatched.
func WithSubRequestBudget(ctx context.Context, maxRequests, maxDepth int) context.Context {
	if maxRequests <= 0 {
		maxRequests = DefaultSubRequestBudget
	}
	if maxDepth <= 0 {
		maxDepth = DefaultSubRequestDepth
	}
	return context.WithValue(ctx, subRequestBudgetKey{}, &subRequestBudget{
		maxRequests: maxRequests,
		maxDepth:    maxDepth,
	})
}

type subRequestBudgetKey struct{}
type subRequestDepthKey struct{}

// subRequestBudget is shared by every subrequest in a call tree. The used
// counter is manipulated atomically so parallel subrequests reserve their
// slice of the budget safely; the nesting depth travels through the request
// context instead, since each branch owns its own depth.
type subRequestBudget struct {
	maxRequests int
	maxDepth    int
	used        atomic.Int64
}

func budgetFromContext(ctx context.Context) *subRequestBudget {
	b, _ := ctx.Value(subRequestBudgetKey{}).(*subRequestBudget)
	if b == nil {
		b = &subRequestBudget{
			maxRequests: DefaultSubRequestBudget,
			maxDepth:    DefaultSubRequestDepth,
		}
	}
	return b
}

func (mx *Mux) dispatchSubRequest(parent *http.Request, method, target string, opts SubRequestOptions) (result *SubResponse, err error) {
	if parent == nil {
		return nil, &SubRequestError{Kind: SubRequestInvalid, cause: errors.New("parent request is nil")}
	}

	parentCtx := parent.Context()

	normMethod := strings.ToUpper(strings.TrimSpace(method))
	if _, ok := methodMap[normMethod]; !ok {
		return nil, &SubRequestError{
			Kind:  SubRequestInvalid,
			cause: fmt.Errorf("unsupported method %q", method),
		}
	}

	u, parseErr := url.Parse(target)
	if parseErr != nil || (!u.IsAbs() && !strings.HasPrefix(target, "/")) {
		return nil, &SubRequestError{
			Kind:  SubRequestInvalid,
			cause: fmt.Errorf("cannot parse target %q: %w", target, parseErr),
		}
	}

	// A canceled parent must not spend any of the shared budget.
	if ctxErr := parentCtx.Err(); ctxErr != nil {
		return nil, &SubRequestError{
			Kind:  SubRequestCanceled,
			cause: ctxErr,
		}
	}

	budget := budgetFromContext(parentCtx)
	depth, _ := parentCtx.Value(subRequestDepthKey{}).(int)

	if depth >= budget.maxDepth {
		return nil, &SubRequestError{
			Kind:        SubRequestDepthExceeded,
			Depth:       depth + 1,
			Requests:    int(budget.used.Load()),
			MaxRequests: budget.maxRequests,
			MaxDepth:    budget.maxDepth,
			cause:       ErrSubRequestDepth,
		}
	}

	// Reserve the request atomically; the reservation counts even if the
	// handler later panics, because the request was in fact dispatched.
	requests := int(budget.used.Add(1))
	if requests > budget.maxRequests {
		return nil, &SubRequestError{
			Kind:        SubRequestBudgetExceeded,
			Depth:       depth + 1,
			Requests:    requests,
			MaxRequests: budget.maxRequests,
			MaxDepth:    budget.maxDepth,
			cause:       ErrSubRequestBudget,
		}
	}

	// The budget and depth travel through the subrequest context. Carrying
	// the budget explicitly means a lazily-created default budget is shared
	// by every nested call in the subtree, exactly like an explicit one.
	subCtx := context.WithValue(parentCtx, subRequestBudgetKey{}, budget)
	subCtx = context.WithValue(subCtx, subRequestDepthKey{}, depth+1)

	subReq, reqErr := http.NewRequestWithContext(subCtx, normMethod, target, opts.Body)
	if reqErr != nil {
		return nil, &SubRequestError{
			Kind:        SubRequestInvalid,
			Depth:       depth + 1,
			Requests:    requests,
			MaxRequests: budget.maxRequests,
			MaxDepth:    budget.maxDepth,
			cause:       reqErr,
		}
	}

	// Copy only the headers the caller explicitly asked for. Authorization
	// and Cookie are ordinary entries here: absent from ForwardHeaders,
	// they never reach the subrequest.
	for _, name := range opts.ForwardHeaders {
		for _, value := range parent.Header.Values(name) {
			subReq.Header.Add(name, value)
		}
	}
	for name, values := range opts.Header {
		for _, value := range values {
			subReq.Header.Add(name, value)
		}
	}

	// A fresh routing context guarantees independent URLParams and route
	// pattern; the parent's routing context is never touched.
	rctx := mx.pool.Get().(*Context)
	rctx.Reset()
	rctx.Routes = mx
	rctx.parentCtx = subCtx
	subReq = subReq.WithContext(context.WithValue(subCtx, RouteCtxKey, rctx))

	rec := newSubResponseWriter()
	defer func() {
		// The routing context must return to the pool on every path so a
		// panicking handler cannot leak (or poison) pooled contexts.
		mx.pool.Put(rctx)

		if recovered := recover(); recovered != nil {
			err = &SubRequestError{
				Kind:        SubRequestPanic,
				Depth:       depth + 1,
				Requests:    requests,
				MaxRequests: budget.maxRequests,
				MaxDepth:    budget.maxDepth,
				Panic:       recovered,
				cause:       fmt.Errorf("%w: %v", ErrSubRequestPanic, recovered),
			}
		}
	}()

	handler := mx.handler
	if handler == nil {
		handler = mx.NotFoundHandler()
	}
	handler.ServeHTTP(rec, subReq)

	// If the parent context ended while the subrequest was in flight, the
	// result is meaningless to its caller: surface an identifiable
	// cancellation error instead of a half-built response.
	if ctxErr := parentCtx.Err(); ctxErr != nil {
		return nil, &SubRequestError{
			Kind:        SubRequestCanceled,
			Depth:       depth + 1,
			Requests:    requests,
			MaxRequests: budget.maxRequests,
			MaxDepth:    budget.maxDepth,
			cause:       ctxErr,
		}
	}

	// Snapshot the routing state before the deferred pool Put resets the
	// routing context for reuse by another request.
	params := RouteParams{
		Keys:   append([]string(nil), rctx.URLParams.Keys...),
		Values: append([]string(nil), rctx.URLParams.Values...),
	}
	return rec.finish(rctx.RoutePattern(), params), nil
}

// SubResponse is the isolated result of an in-process subrequest. It owns its
// status code, headers, trailers, body and streamed chunks and is safe to keep
// after the subrequest has finished.
type SubResponse struct {
	status       int
	header       http.Header
	trailer      http.Header
	body         []byte
	chunks       [][]byte
	flushCount   int
	routePattern string
	urlParams    RouteParams
}

// Status returns the status code written by the subrequest. It defaults to
// http.StatusOK when the handler did not call WriteHeader.
func (sr *SubResponse) Status() int { return sr.status }

// Header returns the response headers captured from the subrequest.
func (sr *SubResponse) Header() http.Header { return sr.header }

// Trailer returns the trailers written by the subrequest, including headers
// declared with the http.TrailerPrefix convention.
func (sr *SubResponse) Trailer() http.Header { return sr.trailer }

// Body returns the full response body as written by the handler, including the
// bytes previously flushed through Flush.
func (sr *SubResponse) Body() []byte { return sr.body }

// FlushCount reports how often the handler called Flush.
func (sr *SubResponse) FlushCount() int { return sr.flushCount }

// FlushedChunks returns the bytes accumulated between successive Flush calls,
// one entry per Flush. Each entry is an independent copy, so later writes
// cannot mutate it; bytes written after the last Flush are kept in Body.
func (sr *SubResponse) FlushedChunks() [][]byte { return sr.chunks }

// RoutePattern returns the chi route pattern matched by the subrequest.
func (sr *SubResponse) RoutePattern() string { return sr.routePattern }

// URLParams returns the URL parameters matched while routing the subrequest.
func (sr *SubResponse) URLParams() RouteParams { return sr.urlParams }

// subResponseWriter captures everything a handler writes to a subrequest. It
// implements http.Flusher so streaming handlers keep their commit semantics,
// and http.Hijacker/http.Pusher so unsupported operations fail with an
// explicit, identifiable error instead of silently going missing.
type subResponseWriter struct {
	header      http.Header
	trailer     http.Header
	status      int
	wroteHeader bool
	body        bytes.Buffer
	chunks      [][]byte
	flushCount  int
}

var (
	_ http.ResponseWriter = (*subResponseWriter)(nil)
	_ http.Flusher        = (*subResponseWriter)(nil)
	_ http.Hijacker       = (*subResponseWriter)(nil)
	_ http.Pusher         = (*subResponseWriter)(nil)
)

func newSubResponseWriter() *subResponseWriter {
	return &subResponseWriter{
		header:  make(http.Header),
		trailer: make(http.Header),
		status:  http.StatusOK,
	}
}

func (w *subResponseWriter) Header() http.Header { return w.header }

func (w *subResponseWriter) WriteHeader(statusCode int) {
	if w.wroteHeader {
		return
	}
	w.wroteHeader = true
	w.status = statusCode
}

func (w *subResponseWriter) Write(p []byte) (int, error) {
	if !w.wroteHeader {
		w.WriteHeader(http.StatusOK)
	}
	return w.body.Write(p)
}

// Flush commits the response (as an implicit WriteHeader when needed) and
// snapshots the bytes accumulated since the previous Flush as a streamed
// chunk. Each chunk is an independent copy.
func (w *subResponseWriter) Flush() {
	if !w.wroteHeader {
		w.WriteHeader(http.StatusOK)
	}
	w.flushCount++
	chunk := append([]byte(nil), w.body.Bytes()...)
	w.chunks = append(w.chunks, chunk)
	w.body.Reset()
}

// Hijack explicitly rejects connection hijacking for in-process subrequests.
func (w *subResponseWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	return nil, nil, ErrSubRequestUnsupported
}

// Push explicitly rejects HTTP/2 server pushes for in-process subrequests.
func (w *subResponseWriter) Push(string, *http.PushOptions) error {
	return ErrSubRequestUnsupported
}

// finish freezes the captured state into a SubResponse, moving trailer-prefixed
// headers into the trailer map the way net/http does for real connections.
func (w *subResponseWriter) finish(routePattern string, params RouteParams) *SubResponse {
	for key, values := range w.header {
		if strings.HasPrefix(key, http.TrailerPrefix) {
			trailerKey := strings.TrimPrefix(key, http.TrailerPrefix)
			for _, value := range values {
				w.trailer.Add(trailerKey, value)
			}
			delete(w.header, key)
		}
	}

	body := make([]byte, 0, w.body.Len())
	for _, chunk := range w.chunks {
		body = append(body, chunk...)
	}
	body = append(body, w.body.Bytes()...)

	return &SubResponse{
		status:       w.status,
		header:       w.header,
		trailer:      w.trailer,
		body:         body,
		chunks:       w.chunks,
		flushCount:   w.flushCount,
		routePattern: routePattern,
		urlParams:    params,
	}
}
