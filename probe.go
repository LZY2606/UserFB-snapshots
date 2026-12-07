package flow

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"slices"
	"strconv"
	"strings"
)

var (
	// ErrProbeUnsupported is returned (wrapped) when a probe handler attempts an
	// operation that cannot be undone during the probational phase, such as
	// Flush, Hijack or Push. Use errors.Is to test for it.
	ErrProbeUnsupported = errors.New("flow: probe handler attempted an unsupported operation")

	// ErrProbeTooLarge is returned (wrapped) when probe request or response
	// buffering exceeds the configured memory and temporary-file limits. The
	// probe is aborted and no further candidates are tried. Use errors.Is to
	// test for it.
	ErrProbeTooLarge = errors.New("flow: probe buffer limit exceeded")
)

var (
	errProbeFlush      = errors.New("Flush cannot be undone during probing")
	errProbeHijack     = errors.New("Hijack cannot be undone during probing")
	errProbePush       = errors.New("Push cannot be undone during probing")
	errProbeNoDecision = errors.New("flow: probe handler returned without accepting or declining")
	errProbeAfterError = errors.New("flow: probe response was already decided")
	declinedSentinel   = errors.New("flow: probe handler declined")
)

// Declined makes a probe handler tell the Mux that it does not want to handle
// the request, so that the next matching route is tried instead.
//
// A handler function registered with [Mux.ProbeHandlerFunc] can simply
// `return flow.Declined()`. An ordinary [http.Handler] registered with
// [Mux.ProbeHandler] can call `w.(*flow.Probe).Decline()` instead. Declining is
// not an error: if every matching probe handler declines, the Mux falls back to
// its normal NotFound (or MethodNotAllowed) behavior.
//
// The returned value is a sentinel: test for it with errors.Is.
func Declined() error { return declinedSentinel }

type probeContextKey struct{}

// ProbeFromContext returns the [*Probe] controlling the request while it is
// being probed, or nil if the request is not being probed.
//
// It is an alternative to asserting the http.ResponseWriter to *Probe. Use it
// when middleware might wrap the ResponseWriter before passing it down the
// chain, in which case the ResponseWriter seen by a handler is no longer the
// *Probe itself (even though writes still reach it).
func ProbeFromContext(r *http.Request) *Probe {
	p, _ := r.Context().Value(probeContextKey{}).(*Probe)
	return p
}

// A [Probe] is the http.ResponseWriter passed to a handler registered with
// [Mux.ProbeHandler] or [Mux.ProbeHandlerFunc] while the request is being
// probed. A handler must call either [Probe.Accept] or [Probe.Decline] (or
// return [Declined] from a ProbeHandlerFunc) to decide the request.
//
// While the request is being probed, headers, status and body written through
// the Probe are buffered rather than sent to the client. If the handler
// declines, the buffer is discarded and the next matching route is tried. If it
// accepts, the buffer is committed to the underlying ResponseWriter and
// subsequent writes pass straight through.
//
// A Probe implements http.Flusher, http.Hijacker, http.Pusher and
// http.ResponseController's unwrapping. Flush, Hijack and Push are rejected
// while probing because they cannot be undone.
type Probe struct {
	w     http.ResponseWriter
	state *probeState
	resp  *probeResponse
}

// Accept commits the response buffered so far to the client and lets the
// handler continue normally, with subsequent writes going straight to the
// underlying http.ResponseWriter.
func (p *Probe) Accept() {
	if p.state.outcome != probePending {
		return
	}
	p.state.outcome = probeAccepted
	p.resp.flush(p.w)
}

// Decline discards all response headers, status and body written so far and
// makes the Mux try the next matching route. The request body already read by
// this handler stays buffered and is replayed from the start for the next
// candidate.
func (p *Probe) Decline() {
	if p.state.outcome != probePending {
		return
	}
	p.state.outcome = probeDeclined
	p.resp.close()
}

// settlePending resolves a Probe left undecided by its handler: writing a
// response counts as accepting it, and doing nothing is a programming error.
func (p *Probe) settlePending() {
	if p.state.outcome != probePending {
		return
	}
	if p.resp.wroteHeader {
		p.Accept()
		return
	}
	p.state.abort(errProbeNoDecision)
}

// Header implements http.ResponseWriter. Until Accept is called it returns a
// private copy of the response headers, so mutations do not leak to the client
// or to the next candidate.
func (p *Probe) Header() http.Header {
	if p.state.outcome == probeAccepted {
		return p.w.Header()
	}
	return p.resp.header
}

// WriteHeader implements http.ResponseWriter. Until Accept is called the status
// code is only recorded. If the handler accepts, the recorded status is written
// before the buffered body.
func (p *Probe) WriteHeader(code int) {
	switch p.state.outcome {
	case probeAccepted:
		p.w.WriteHeader(code)
	case probePending:
		if code >= 100 && code <= 199 {
			// Informational responses are unobservable by any candidate.
			return
		}
		if p.resp.wroteHeader {
			return
		}
		p.resp.status = code
		p.resp.wroteHeader = true
	default:
		// Declined or aborted: ignore. The handler sees an error on its next
		// Write, if any.
	}
}

// Write implements http.ResponseWriter. Until Accept is called, data is
// buffered within the probe limits. If a limit is exceeded, the probe is
// aborted and no further candidates are tried.
func (p *Probe) Write(b []byte) (int, error) {
	switch p.state.outcome {
	case probeAccepted:
		return p.w.Write(b)
	case probePending:
		if !p.resp.wroteHeader {
			p.resp.status = http.StatusOK
			p.resp.wroteHeader = true
		}
		if err := p.resp.body.write(b); err != nil {
			p.state.abort(err)
			return 0, err
		}
		return len(b), nil
	default:
		return 0, fmt.Errorf("%w: %w", ErrProbeUnsupported, errProbeAfterError)
	}
}

// ReadFrom implements io.ReaderFrom. Data is copied through Write so the probe
// buffer limits are always enforced.
func (p *Probe) ReadFrom(src io.Reader) (int64, error) {
	buf := make([]byte, 32*1024)
	var total int64
	for {
		n, err := src.Read(buf)
		if n > 0 {
			written, werr := p.Write(buf[:n])
			total += int64(written)
			if werr != nil {
				return total, werr
			}
		}
		if err == io.EOF {
			return total, nil
		}
		if err != nil {
			return total, err
		}
	}
}

// Flush implements http.Flusher. Flushing cannot be undone, so it is rejected
// during probing: it aborts the probe and returns ErrProbeUnsupported. After
// Accept it is forwarded to the underlying writer.
func (p *Probe) Flush() {
	_ = p.FlushError()
}

// FlushError is used by http.ResponseController. It makes the rejection of
// Flush during probing explicit by returning ErrProbeUnsupported.
func (p *Probe) FlushError() error {
	if p.state.outcome == probeAccepted {
		if f, ok := p.w.(http.Flusher); ok {
			f.Flush()
		}
		return nil
	}
	err := fmt.Errorf("%w: %w", ErrProbeUnsupported, errProbeFlush)
	p.state.abort(err)
	return err
}

// Hijack implements http.Hijacker. Hijacking cannot be undone, so it is rejected
// during probing: it aborts the probe and returns ErrProbeUnsupported. After
// Accept it is forwarded to the underlying writer.
func (p *Probe) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	if p.state.outcome == probeAccepted {
		if hj, ok := p.w.(http.Hijacker); ok {
			return hj.Hijack()
		}
		return nil, nil, http.ErrNotSupported
	}
	err := fmt.Errorf("%w: %w", ErrProbeUnsupported, errProbeHijack)
	p.state.abort(err)
	return nil, nil, err
}

// Push implements http.Pusher. Pushing cannot be undone, so it is rejected during
// probing: it aborts the probe and returns ErrProbeUnsupported. After Accept it
// is forwarded to the underlying writer.
func (p *Probe) Push(target string, opts *http.PushOptions) error {
	if p.state.outcome == probeAccepted {
		if pusher, ok := p.w.(http.Pusher); ok {
			return pusher.Push(target, opts)
		}
		return http.ErrNotSupported
	}
	err := fmt.Errorf("%w: %w", ErrProbeUnsupported, errProbePush)
	p.state.abort(err)
	return err
}

// Unwrap returns the underlying http.ResponseWriter, which lets
// http.ResponseController discover optional interfaces. Note that the
// Controller prefers the methods on Probe itself, so Flush and Hijack still
// observe the probational restrictions.
func (p *Probe) Unwrap() http.ResponseWriter { return p.w }

type probeOutcome uint8

const (
	probePending probeOutcome = iota
	probeAccepted
	probeDeclined
	probeAborted
)

type probeState struct {
	outcome probeOutcome
	err     error
	body    *probeSpool
}

func (s *probeState) abort(err error) {
	if s.outcome == probePending {
		s.outcome = probeAborted
		s.err = err
	}
}

type probeResponse struct {
	header      http.Header
	status      int
	wroteHeader bool
	body        *probeSpool
}

func (r *probeResponse) flush(w http.ResponseWriter) {
	dst := w.Header()
	clear(dst)
	for k, vv := range r.header {
		dst[k] = slices.Clone(vv)
	}

	// A fully buffered response has a known length, so set it unless the handler
	// supplied one. This mirrors what net/http does for bodies it buffers and
	// keeps keep-alive working for responses written before Accept.
	if _, ok := dst["Content-Length"]; !ok && bodyAllowed(r.status) {
		dst.Set("Content-Length", strconv.FormatInt(r.body.size, 10))
	}

	if r.wroteHeader {
		w.WriteHeader(r.status)
	}
	if r.body.size > 0 {
		_ = r.body.copyTo(w)
	}
	r.body.close()
}

func bodyAllowed(status int) bool {
	switch {
	case status >= 100 && status <= 199, status == http.StatusNoContent, status == http.StatusNotModified:
		return false
	}
	return true
}

func (r *probeResponse) close() { r.body.close() }

// probeBodyReader is one candidate's view of r.Body. Bytes already consumed by
// earlier candidates are replayed from the shared spool; newly read bytes are
// recorded into it. Once the probe is accepted or aborted, reads pass through
// (or stop) without recording.
type probeBodyReader struct {
	state *probeState
	under io.Reader
	off   int64
}

func (b *probeBodyReader) Read(p []byte) (int, error) {
	spool := b.state.body

	if b.off < spool.size {
		n, err := spool.readAt(b.off, p)
		if n > 0 {
			b.off += int64(n)
		}
		if err == io.EOF && n > 0 {
			err = nil
		}
		return n, err
	}

	switch b.state.outcome {
	case probeAccepted:
		return b.under.Read(p)
	case probePending:
		n, err := b.under.Read(p)
		if n > 0 {
			if werr := spool.write(p[:n]); werr != nil {
				b.state.abort(werr)
				return 0, werr
			}
			b.off += int64(n)
		}
		return n, err
	default:
		return 0, io.EOF
	}
}

func (b *probeBodyReader) Close() error {
	if c, ok := b.under.(io.Closer); ok {
		return c.Close()
	}
	return nil
}

type probeRoute struct {
	method   string
	segments []string
	wildcard bool
	handler  http.Handler

	middlewares []func(http.Handler) http.Handler
	memoryLimit int64
	diskLimit   int64
	tempDir     string
}

func (r *probeRoute) match(rq *http.Request, urlSegments []string) bool {
	return matchSegments(rq, urlSegments, r.segments, r.wildcard)
}

// ProbeHandler registers a handler that participates in probe routing for the
// given request path pattern and HTTP methods. It mirrors [Mux.Handle], but the
// handler is tried rather than executed immediately.
//
// The handler receives a [*Probe] as its http.ResponseWriter (assert
// `w.(*flow.Probe)` when it needs to accept or decline; if middleware wraps the
// writer, use [ProbeFromContext] instead). It must decide the request by calling
// [Probe.Accept] or [Probe.Decline]. If it declines, all buffered response data
// is discarded, the request body is replayed from the start, and the next
// matching probe route is tried. Each candidate gets its own request context and
// path parameters; the original request and the client response are never
// touched by a declining candidate, but request cancellation still propagates.
//
// Request bodies and response data are buffered in memory up to
// [Mux.ProbeMemoryLimit] and spilled to temporary files up to
// [Mux.ProbeDiskLimit]; exceeding either limit aborts the request with a 500
// response and no further candidates are tried.
//
// Probe routes are tried in registration order, and only when no ordinary
// [Mux.Handle] route matches. If all candidates decline, the Mux falls back to
// its NotFound handler. GET registrations implicitly match HEAD, as with
// Handle.
func (m *Mux) ProbeHandler(pattern string, handler http.Handler, methods ...string) {
	m.addProbeRoute(pattern, handler, methods)
}

// ProbeHandlerFunc is the probe counterpart of [Mux.HandleFunc]. The function
// receives a [*Probe] so it can call Accept or Decline directly. Return nil
// after Accept, return [Declined] to try the next route, or return any other
// error to abort the request with a 500 response. Returning nil without
// deciding is an error unless the handler already wrote a response, in which
// case the response is accepted.
func (m *Mux) ProbeHandlerFunc(pattern string, fn func(w *Probe, r *http.Request) error, methods ...string) {
	m.addProbeRoute(pattern, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		p := ProbeFromContext(r)
		if p == nil {
			// Middleware replaced the request context, so the Probe is
			// unreachable. Fall back to the writer, which is the Probe unless
			// middleware also wrapped it.
			var ok bool
			p, ok = w.(*Probe)
			if !ok {
				p = nil
			}
		}
		if p == nil {
			panic("flow: probe handler is unreachable; middleware must preserve the request context or ResponseWriter")
		}
		err := fn(p, r)
		switch {
		case err == nil:
			// Decided by the function itself, or left pending for the caller
			// to resolve.
		case errors.Is(err, declinedSentinel):
			p.Decline()
		default:
			p.state.abort(err)
		}
	}), methods)
}

func (m *Mux) addProbeRoute(pattern string, handler http.Handler, methods []string) {
	if slices.Contains(methods, http.MethodGet) && !slices.Contains(methods, http.MethodHead) {
		methods = append(methods, http.MethodHead)
	}

	if len(methods) == 0 {
		methods = AllMethods
	}

	// A reference to the Mux's middleware slice is taken when a probe route is
	// registered: middleware registered later applies to later routes, and
	// groups isolate their middleware exactly like Handle does.
	route := probeRoute{
		handler:     handler,
		middlewares: slices.Clone(m.middlewares),
		memoryLimit: m.ProbeMemoryLimit,
		diskLimit:   m.ProbeDiskLimit,
		tempDir:     m.ProbeTempDir,
	}

	for _, method := range methods {
		r := route
		r.method = strings.ToUpper(method)
		r.segments = strings.Split(pattern, "/")
		r.wildcard = strings.HasSuffix(pattern, "/...")
		*m.probeRoutes = append(*m.probeRoutes, r)
	}

	m.compilePattern(pattern)
}

type probeCandidate struct {
	route *probeRoute
	req   *http.Request
}

func (m *Mux) probeBufferConfig(candidates []probeCandidate) probeBudget {
	// The body spool is shared by every candidate, so use the tightest limit
	// configured among them. Only limits explicitly set on the route(s) are
	// considered; zero means "use the default".
	var mem, disk int64
	dir := ""

	for _, c := range candidates {
		if c.route.memoryLimit > 0 && (mem == 0 || c.route.memoryLimit < mem) {
			mem = c.route.memoryLimit
		}
		if c.route.diskLimit > 0 && (disk == 0 || c.route.diskLimit < disk) {
			disk = c.route.diskLimit
		}
		if dir == "" {
			dir = c.route.tempDir
		}
	}

	if mem <= 0 {
		mem = 8 << 20
	}
	if disk <= 0 {
		disk = 64 << 20
	}
	if dir == "" {
		dir = os.TempDir()
	}

	return probeBudget{memoryLimit: mem, diskLimit: disk, dir: dir}
}

// tryProbeRoutes tries each matching probe route in order after every ordinary
// route has been ruled out. It reports whether the response has been handled
// (accepted or aborted), and whether at least one candidate was actually tried
// (that is, matched the path and HTTP method) and declined.
//
// Probe routes whose path matches contribute their methods to allowedMethods,
// so a request with the wrong method still yields the usual 405 behavior. A
// declined candidate's method is not special-cased: if every candidate that
// could run declined, the caller falls back to NotFound even though other probe
// routes on the path might exist.
func (m *Mux) tryProbeRoutes(w http.ResponseWriter, r *http.Request, urlSegments []string, allowedMethods *[]string) (handled, tried bool) {
	if m.probeRoutes == nil || len(*m.probeRoutes) == 0 {
		return false, false
	}

	// First pass: find every candidate that matches the path and method. The
	// probe budget is shared by all of them and must respect the tightest
	// configured limit among them, so that a later candidate cannot be given
	// more room than an earlier one was promised.
	var candidates []probeCandidate
	budget := probeBudget{}
	for i := range *m.probeRoutes {
		route := &(*m.probeRoutes)[i]

		// Match against a clone so that path parameters and any request
		// mutations stay isolated per candidate. Matching does not consume the
		// body, so the probe budget is not touched here.
		cand := r.Clone(r.Context())
		if !route.match(cand, urlSegments) {
			continue
		}

		if !slices.Contains(*allowedMethods, route.method) {
			*allowedMethods = append(*allowedMethods, route.method)
		}

		if cand.Method != route.method {
			continue
		}

		candidates = append(candidates, probeCandidate{route: route, req: cand})
	}

	if len(candidates) == 0 {
		return false, false
	}

	budget = m.probeBufferConfig(candidates)

	var bodySpool *probeSpool
	defer func() {
		if bodySpool != nil {
			bodySpool.close()
		}
	}()

	for _, c := range candidates {
		route := c.route
		tried = true
		if bodySpool == nil {
			bodySpool = newProbeSpool(&budget)
		}

		st := &probeState{outcome: probePending, body: bodySpool}
		cand := c.req
		under := r.Body
		if under == nil {
			under = http.NoBody
		}
		cand.Body = &probeBodyReader{state: st, under: under}
		if c.req.GetBody != nil {
			// Make GetBody re-read from the probe spool instead of bypassing it
			// and reading the original body directly. This keeps handlers such
			// as ParseMultipartForm replayable and inside the probe budget.
			cand.GetBody = func() (io.ReadCloser, error) {
				return &probeBodyReader{state: st, under: under}, nil
			}
		}

		respBudget := bodySpool.budget
		pw := &Probe{
			w:     w,
			state: st,
			resp: &probeResponse{
				header: w.Header().Clone(),
				body:   newProbeSpool(respBudget),
			},
		}

		// Make the Probe reachable from handlers even when middleware wraps the
		// ResponseWriter. WithContext keeps the matched path values and body.
		cand = cand.WithContext(context.WithValue(cand.Context(), probeContextKey{}, pw))

		// A panicking handler must not leave a response buffer allocated or a
		// temp file behind; the panic still propagates to the server.
		func() {
			panicked := true
			defer func() {
				if panicked {
					pw.resp.close()
				}
			}()
			wrapMiddleware(route.middlewares, route.handler).ServeHTTP(pw, cand)
			panicked = false
		}()

		// A handler (or a middleware that short-circuited the chain) that wrote
		// a response but did not decide is treated as accepting it. A handler
		// that did neither is a programming error. ProbeHandlerFunc returns an
		// error when it cannot reach the Probe at all; preserve that error.
		if pw.resp.wroteHeader {
			pw.Accept()
		} else {
			pw.settlePending()
		}

		switch st.outcome {
		case probeAccepted:
			// Accept already flushed and closed the response buffer.
			return true, true
		case probeAborted:
			// Buffer limits and irreversible operations terminate probing:
			// discard the partial response and do not try later candidates.
			pw.resp.close()
			http.Error(w, http.StatusText(http.StatusInternalServerError), http.StatusInternalServerError)
			return true, true
		default: // probeDeclined
			pw.resp.close()
		}
	}

	return false, tried
}

// probeBudget tracks the memory and temporary-file bytes used by all buffers
// belonging to one probe attempt: the replayed request body plus the response
// buffer of the current candidate.
type probeBudget struct {
	memoryLimit int64
	diskLimit   int64
	memUsed     int64
	diskUsed    int64
	dir         string
}

func (b *probeBudget) remaining() int64 {
	return b.memoryLimit + b.diskLimit - b.memUsed - b.diskUsed
}

// probeSpool is an append-only byte buffer that stores the first part in memory
// and overflows into a temporary file, respecting the shared probeBudget. Spools
// are used from a single goroutine; file offsets are tracked explicitly because
// replay reads can move them backwards.
type probeSpool struct {
	budget   *probeBudget
	mem      []byte
	file     *os.File
	fileOff  int64
	diskUsed int64
	size     int64
	closed   bool
}

func newProbeSpool(b *probeBudget) *probeSpool {
	return &probeSpool{budget: b}
}

func (s *probeSpool) write(p []byte) error {
	if len(p) == 0 || s.closed {
		return nil
	}

	if int64(len(p)) > s.budget.remaining() {
		return fmt.Errorf("%w: cannot buffer %d more bytes (memory limit %d, disk limit %d)", ErrProbeTooLarge, len(p), s.budget.memoryLimit, s.budget.diskLimit)
	}

	memRoom := s.budget.memoryLimit - s.budget.memUsed
	toMem := int64(len(p))
	if toMem > memRoom {
		toMem = memRoom
	}
	if toMem > 0 {
		s.mem = append(s.mem, p[:toMem]...)
		s.budget.memUsed += toMem
	}

	if rest := p[toMem:]; len(rest) > 0 {
		if s.file == nil {
			f, err := os.CreateTemp(s.budget.dir, "flow-probe-*")
			if err != nil {
				return fmt.Errorf("flow: probe create temp file: %w", err)
			}
			s.file = f
		}
		if _, err := s.file.Seek(s.fileOff, io.SeekStart); err != nil {
			return fmt.Errorf("flow: probe temp file: %w", err)
		}
		n, err := s.file.Write(rest)
		s.diskUsed += int64(n)
		s.budget.diskUsed += int64(n)
		if err != nil {
			return fmt.Errorf("flow: probe temp file: %w", err)
		}
		s.fileOff += int64(n)
	}

	s.size += int64(len(p))
	return nil
}

// readAt reads up to len(p) bytes at offset off, returning io.EOF when off is at
// or beyond the end of the buffered data.
func (s *probeSpool) readAt(off int64, p []byte) (int, error) {
	if off >= s.size {
		return 0, io.EOF
	}
	if off < int64(len(s.mem)) {
		return copy(p, s.mem[off:]), nil
	}
	if s.file == nil {
		return 0, io.EOF
	}
	if _, err := s.file.Seek(off-int64(len(s.mem)), io.SeekStart); err != nil {
		return 0, err
	}
	n, err := s.file.Read(p)
	if err == io.EOF && n > 0 {
		err = nil
	}
	// Leave the append offset in sync with wherever the read left the handle, so
	// the next write does not overwrite replayed bytes.
	s.fileOff = off - int64(len(s.mem)) + int64(n)
	return n, err
}

func (s *probeSpool) copyTo(w io.Writer) error {
	buf := make([]byte, 32*1024)
	for off := int64(0); off < s.size; {
		n, err := s.readAt(off, buf)
		if n > 0 {
			if _, werr := w.Write(buf[:n]); werr != nil {
				return werr
			}
			off += int64(n)
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				return nil
			}
			return err
		}
		if n == 0 {
			return nil
		}
	}
	return nil
}

func (s *probeSpool) close() {
	if s.closed {
		return
	}
	s.closed = true
	s.budget.memUsed -= int64(len(s.mem))
	s.budget.diskUsed -= s.diskUsed
	s.mem = nil
	if s.file != nil {
		name := s.file.Name()
		s.file.Close()
		os.Remove(name)
		s.file = nil
	}
}
