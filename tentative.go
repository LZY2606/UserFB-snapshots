package flow

import (
	"bufio"
	"bytes"
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"os"
	"regexp"
	"slices"
	"strings"
)

// Decline is the sentinel error returned by a TentativeHandlerFunc to
// indicate that it does not want to handle the request. It is not an error
// condition: when it is returned the Mux tries the next matching tentative
// route, and if every candidate declines the request falls through to the
// regular NotFound handler.
var Decline = errors.New("flow: tentative handler declined to handle the request")

// TentativeHandlerFunc is a handler that may tentatively try to handle a
// request. Returning the Decline sentinel hands the request to the next
// matching tentative route; any other non-nil error terminates request
// processing with a 500 Internal Server Error.
//
// While a tentative handler is running the request body is replayed from a
// buffer, so every candidate reads the same body from the beginning, and
// everything written to the http.ResponseWriter is staged instead of being
// sent to the client. The staged output is committed only when the handler
// accepts the request (returns nil); on Decline it is discarded.
//
// Irreversible response actions are unavailable while a tentative handler is
// running. The response writer does not implement http.Flusher, so a
// http.Flusher type assertion fails and http.NewResponseController(w).Flush
// returns http.ErrNotSupported; Hijack similarly returns an error without
// taking over the connection. Nothing can therefore leak to the client or
// hijack the connection. If the handler propagates that error the request
// ends with a 500; if it returns Decline instead the next candidate can
// still run safely. Buffering failures (for example exceeding the configured
// memory or temporary-file budget) are reported as write errors and
// terminate the request with a 500 rather than trying further candidates.
type TentativeHandlerFunc func(http.ResponseWriter, *http.Request) error

var (
	// errTentativeIrreversible is returned when a tentative handler
	// attempts to hijack the connection, which can never be replayed for
	// another candidate.
	errTentativeIrreversible = errors.New("flow: Hijack is not permitted in tentative handlers")

	// errTentativeBudget is returned by a spool when a write would exceed
	// the configured buffering budget.
	errTentativeBudget = errors.New("flow: tentative buffering budget exceeded")
)

const (
	defaultTentativeMemoryLimit   int64 = 32 << 10 // 32 KiB held in memory before spilling to a temp file
	defaultTentativeTempFileLimit int64 = 1 << 20  // 1 MiB maximum temp-file size per buffer
)

// tentativeErrKey is the context key under which a tentative handler's
// returned error is stored for the current candidate.
type tentativeErrKey struct{}

// tentativeAdapter makes a TentativeHandlerFunc look like an http.Handler so
// that it can be wrapped by the standard middleware chain. The handler's
// returned error is recorded in the per-candidate context holder rather than
// on the adapter itself, so concurrent requests never share state.
type tentativeAdapter struct {
	fn TentativeHandlerFunc
}

func (a *tentativeAdapter) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	err := a.fn(w, r)
	if holder, ok := r.Context().Value(tentativeErrKey{}).(*tentativeErrHolder); ok {
		holder.err = err
	}
}

// tentativeErrHolder carries a tentative handler's result for one candidate
// invocation.
type tentativeErrHolder struct {
	err error
}

// HandleTentative registers a tentative handler for the given request path
// pattern and HTTP methods. Unlike handlers registered via Handle or
// HandleFunc, a tentative handler may return Decline to let the next matching
// route try the request. Regular routes keep their existing first-match-wins
// behavior; only routes registered through this method participate in
// tentative routing.
//
// The same pattern matching rules and GET-implies-HEAD behavior as Handle
// apply.
func (m *Mux) HandleTentative(pattern string, handler TentativeHandlerFunc, methods ...string) {
	if slices.Contains(methods, http.MethodGet) && !slices.Contains(methods, http.MethodHead) {
		methods = append(methods, http.MethodHead)
	}

	if len(methods) == 0 {
		methods = AllMethods
	}

	adapter := &tentativeAdapter{fn: handler}

	for _, method := range methods {
		route := route{
			method:    strings.ToUpper(method),
			segments:  strings.Split(pattern, "/"),
			wildcard:  strings.HasSuffix(pattern, "/..."),
			handler:   m.wrap(adapter),
			tentative: adapter,
		}

		*m.routes = append(*m.routes, route)
	}

	// Compile any regular expression patterns and add them to the
	// compiledRXPatterns map.
	for _, segment := range strings.Split(pattern, "/") {
		if strings.HasPrefix(segment, ":") {
			_, rxPattern, containsRx := strings.Cut(segment, "|")
			if containsRx {
				compiledRXPatternsMu.Lock()
				compiledRXPatterns[rxPattern] = regexp.MustCompile(rxPattern)
				compiledRXPatternsMu.Unlock()
			}
		}
	}
}

// tentativeLimits returns the configured buffering limits, substituting
// defaults for any value that is zero or negative.
func (m *Mux) tentativeLimits() (memLimit, fileLimit int64) {
	memLimit = m.TentativeMemoryLimit
	if memLimit <= 0 {
		memLimit = defaultTentativeMemoryLimit
	}

	fileLimit = m.TentativeTempFileLimit
	if fileLimit <= 0 {
		fileLimit = defaultTentativeTempFileLimit
	}

	return memLimit, fileLimit
}

// spool is a size-capped buffer that stays in memory until it exceeds
// memLimit, at which point it spills to a temporary file. Writes that would
// take the total size beyond memLimit+fileLimit fail with errTentativeBudget.
type spool struct {
	mem       bytes.Buffer
	file      *os.File
	name      string
	written   int64
	memLimit  int64
	fileLimit int64
}

func newSpool(memLimit, fileLimit int64) *spool {
	return &spool{
		memLimit:  memLimit,
		fileLimit: fileLimit,
	}
}

func (s *spool) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}

	if s.written+int64(len(p)) > s.memLimit+s.fileLimit {
		return 0, errTentativeBudget
	}

	if s.file == nil && s.written+int64(len(p)) > s.memLimit {
		f, err := os.CreateTemp("", "flow-tentative-*")
		if err != nil {
			return 0, err
		}

		if _, err := f.Write(s.mem.Bytes()); err != nil {
			f.Close()
			os.Remove(f.Name())
			return 0, err
		}

		s.file = f
		s.name = f.Name()
		s.mem.Reset()
	}

	if s.file != nil {
		n, err := s.file.Write(p)
		s.written += int64(n)
		return n, err
	}

	n, err := s.mem.Write(p)
	s.written += int64(n)
	return n, err
}

// reader returns a fresh reader over the buffered contents, starting at the
// beginning. It may be called repeatedly to give each tentative candidate its
// own independent reader.
func (s *spool) reader() io.Reader {
	if s.file != nil {
		return io.NewSectionReader(s.file, 0, s.written)
	}

	return bytes.NewReader(s.mem.Bytes())
}

// close releases any temporary file. It is safe to call more than once.
func (s *spool) close() {
	if s.file == nil {
		return
	}

	f := s.file
	s.file = nil
	f.Close()
	os.Remove(s.name)
}

// tentativeTrial owns the buffered request body and the bookkeeping for one
// request that touches a tentative route.
type tentativeTrial struct {
	memLimit  int64
	fileLimit int64

	body     *spool
	bodyDone bool
	bodyErr  error

	spools []*spool
}

func newTentativeTrial(memLimit, fileLimit int64) *tentativeTrial {
	return &tentativeTrial{
		memLimit:  memLimit,
		fileLimit: fileLimit,
	}
}

// bufferBody reads the original request body into a spool exactly once, so
// that every candidate can be handed a fresh reader over identical contents.
func (t *tentativeTrial) bufferBody(r *http.Request) error {
	if t.bodyDone {
		return t.bodyErr
	}

	t.bodyDone = true

	if r.Body == nil || r.Body == http.NoBody {
		return nil
	}

	t.body = newSpool(t.memLimit, t.fileLimit)

	if _, err := io.Copy(t.body, r.Body); err != nil {
		t.body.close()
		t.body = nil
		t.bodyErr = err
		return err
	}

	return nil
}

// candidateRequest returns an isolated clone of the request with a fresh
// reader over the buffered body. Path values and context changes made while
// handling one candidate never leak into another, while cancellation of the
// original request still propagates because Clone shares the context.
func (t *tentativeTrial) candidateRequest(base *http.Request) (*http.Request, error) {
	if err := t.bufferBody(base); err != nil {
		return nil, err
	}

	req := base.Clone(base.Context())

	if t.body != nil {
		req.Body = io.NopCloser(t.body.reader())
		req.GetBody = func() (io.ReadCloser, error) {
			return io.NopCloser(t.body.reader()), nil
		}
	}

	return req, nil
}

// restoreBody gives the shared request a fresh reader over the buffered body
// so that a regular route or the NotFound handler can still read it after one
// or more tentative candidates have run.
func (t *tentativeTrial) restoreBody(r *http.Request) {
	if t.body == nil {
		return
	}

	r.Body = io.NopCloser(t.body.reader())
	r.GetBody = func() (io.ReadCloser, error) {
		return io.NopCloser(t.body.reader()), nil
	}
}

// cleanup discards every buffer, removing any temporary files that were
// created.
func (t *tentativeTrial) cleanup() {
	if t.body != nil {
		t.body.close()
	}

	for _, s := range t.spools {
		s.close()
	}
}

// tentativeResponseWriter stages everything a tentative handler writes so
// that none of it reaches the real client unless the handler accepts. It
// deliberately does not implement http.Flusher or an Unwrap method: optional
// interfaces such as http.Flusher are hidden rather than passed through to
// the underlying connection, so flush attempts fail explicitly.
type tentativeResponseWriter struct {
	header http.Header

	status int
	wrote  bool

	// failErr is set when a staged write fails (typically because the
	// buffering budget was exceeded or a temp-file write failed). Such an
	// attempt can never be committed, even if the handler ignores the
	// returned write error.
	failErr error

	spool               *spool
	memLimit, fileLimit int64
}

func newTentativeResponseWriter(memLimit, fileLimit int64) *tentativeResponseWriter {
	return &tentativeResponseWriter{
		header:    make(http.Header),
		memLimit:  memLimit,
		fileLimit: fileLimit,
	}
}

func (w *tentativeResponseWriter) Header() http.Header {
	return w.header
}

func (w *tentativeResponseWriter) WriteHeader(statusCode int) {
	if w.wrote {
		return
	}

	w.wrote = true
	w.status = statusCode
}

func (w *tentativeResponseWriter) Write(p []byte) (int, error) {
	if !w.wrote {
		w.WriteHeader(http.StatusOK)
	}

	if w.spool == nil {
		w.spool = newSpool(w.memLimit, w.fileLimit)
	}

	n, err := w.spool.Write(p)
	if err != nil && w.failErr == nil {
		// The buffering budget was exceeded (or a temp-file write failed):
		// the attempt can no longer be committed, even if the handler
		// ignores the returned write error.
		w.failErr = err
	}

	return n, err
}

// Hijack intercepts connection hijacking, which can never be replayed for
// another candidate. It returns an error without hijacking anything. As with
// Flush (which is refused by not implementing http.Flusher at all), the
// handler's own return value decides what happens next: propagating the error
// terminates the request with a 500, while returning Decline lets the next
// candidate try. Nothing is ever actually hijacked, so continuing is safe.
func (w *tentativeResponseWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	return nil, nil, errTentativeIrreversible
}

func (w *tentativeResponseWriter) discard() {
	if w.spool != nil {
		w.spool.close()
	}
}

// commit copies the staged status, headers and body onto the real response
// writer. It is only called after the handler has accepted the request.
func (w *tentativeResponseWriter) commit(dst http.ResponseWriter, trial *tentativeTrial) {
	for key, values := range w.header {
		dst.Header()[key] = slices.Clone(values)
	}

	if w.wrote {
		dst.WriteHeader(w.status)
	}

	if w.spool != nil {
		// Ownership of the spool passes to the trial so that its temporary
		// file is removed during cleanup.
		trial.spools = append(trial.spools, w.spool)
		_, _ = io.Copy(dst, w.spool.reader())
	}
}

// withErrHolder returns a child context carrying a fresh error holder for one
// candidate invocation.
func withErrHolder(ctx context.Context) (context.Context, *tentativeErrHolder) {
	holder := &tentativeErrHolder{}
	return context.WithValue(ctx, tentativeErrKey{}, holder), holder
}
