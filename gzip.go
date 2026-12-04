package gziphandler // import "github.com/NYTimes/gziphandler"

import (
	"bufio"
	"compress/gzip"
	"fmt"
	"io"
	"mime"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
)

const (
	vary            = "Vary"
	acceptEncoding  = "Accept-Encoding"
	contentEncoding = "Content-Encoding"
	contentType     = "Content-Type"
	contentLength   = "Content-Length"
)

type codings map[string]float64

const (
	// DefaultQValue is the default qvalue to assign to an encoding if no explicit qvalue is set.
	// This is actually kind of ambiguous in RFC 2616, so hopefully it's correct.
	// The examples seem to indicate that it is.
	DefaultQValue = 1.0

	// DefaultMinSize is the default minimum size until we enable gzip compression.
	// 1500 bytes is the MTU size for the internet since that is the largest size allowed at the network layer.
	// If you take a file that is 1300 bytes and compress it to 800 bytes, it’s still transmitted in that same 1500 byte packet regardless, so you’ve gained nothing.
	// That being the case, you should restrict the gzip compression to files with a size greater than a single packet, 1400 bytes (1.4KB) is a safe value.
	DefaultMinSize = 1400
)

// gzipWriterPools stores a sync.Pool for each compression level for reuse of
// gzip.Writers. Use poolIndex to covert a compression level to an index into
// gzipWriterPools.
var gzipWriterPools [gzip.BestCompression - gzip.BestSpeed + 2]*sync.Pool

func init() {
	for i := gzip.BestSpeed; i <= gzip.BestCompression; i++ {
		addLevelPool(i)
	}
	addLevelPool(gzip.DefaultCompression)
}

// poolIndex maps a compression level to its index into gzipWriterPools. It
// assumes that level is a valid gzip compression level.
func poolIndex(level int) int {
	// gzip.DefaultCompression == -1, so we need to treat it special.
	if level == gzip.DefaultCompression {
		return gzip.BestCompression - gzip.BestSpeed + 1
	}
	return level - gzip.BestSpeed
}

func addLevelPool(level int) {
	gzipWriterPools[poolIndex(level)] = &sync.Pool{
		New: func() interface{} {
			// NewWriterLevel only returns error on a bad level, we are guaranteeing
			// that this will be a valid level so it is okay to ignore the returned
			// error.
			w, _ := gzip.NewWriterLevel(nil, level)
			return w
		},
	}
}

// GzipResponseWriter provides an http.ResponseWriter interface, which gzips
// bytes before writing them to the underlying response. This doesn't close the
// writers, so don't forget to do that.
// It can be configured to skip response smaller than minSize.
//
// # Buffering and streaming contract
//
// Responses that are written normally (without an explicit Flush) keep the
// historical small-response policy: the leading bytes are buffered and the
// encoding is chosen only once the response is known to be compressible,
// which requires an empty Content-Encoding, an acceptable Content-Type and a
// size (a declared Content-Length or the accumulated buffer) at or above
// MinSize. A response that finishes below MinSize is therefore sent verbatim
// without gzip.
//
// A call to Flush is an explicit commit point: the data already buffered
// must be delivered now. At that instant the encoding decision is made from
// the Content-Type currently set, the Accept-Encoding negotiated on the
// request and the Content-Encoding already present on the response, and the
// decision is locked for the rest of the response. Later writes never switch
// between plain and gzip, regardless of how large they grow. Flush also
// commits the final response headers when no body byte has been written yet,
// so the client receives the headers promptly.
//
// Informational 1xx status codes (such as 103 Early Hints) are forwarded to
// the underlying ResponseWriter immediately. They are never stored as the
// final status and never create a gzip writer or influence the decision.
//
// HEAD requests and responses with status 204 or 304 are never compressed:
// no Content-Encoding: gzip is added by this writer and no gzip stream or
// footer is ever emitted for them.
type GzipResponseWriter struct {
	http.ResponseWriter
	index int // Index for gzipWriterPools.
	gw    *gzip.Writer

	code int // Saves the WriteHeader value.

	minSize int    // Specifies the minimum response size to gzip. If the response length is bigger than this value, it is compressed.
	buf     []byte // Holds the first part of the write before reaching the minSize or the end of the write.
	ignore  bool   // If true, then we immediately passthru writes to the underlying ResponseWriter.

	contentTypes []parsedContentType // Only compress if the response is one of these content-types. All are accepted if empty.

	// method is the request method, used to bypass compression for HEAD.
	method string
	// acceptEncodingHeader records the request's Accept-Encoding header so
	// the Flush commit can honor the negotiation. The middleware only
	// installs this writer when gzip was accepted with a positive q-value;
	// an empty value means the writer was constructed directly and keeps
	// the historical behavior of assuming gzip is available.
	acceptEncodingHeader string

	// headerSent reports that the final status has been forwarded to the
	// underlying ResponseWriter exactly once.
	headerSent bool
	// gzipPending reports that gzip was chosen but no entity bytes have been
	// fed to the gzip writer yet, so the pooled encoder has not been created.
	gzipPending bool
	// closed makes Close idempotent so an explicit handler Close plus the
	// middleware's deferred Close return the pooled writer exactly once.
	closed bool
}

type GzipResponseWriterWithCloseNotify struct {
	*GzipResponseWriter
}

func (w GzipResponseWriterWithCloseNotify) CloseNotify() <-chan bool {
	return w.ResponseWriter.(http.CloseNotifier).CloseNotify()
}

// Write appends data to the gzip writer.
func (w *GzipResponseWriter) Write(b []byte) (int, error) {
	// GZIP responseWriter is initialized. Use the GZIP responseWriter.
	if w.gw != nil {
		return w.gw.Write(b)
	}

	// If we have already decided not to use GZIP, immediately passthrough.
	if w.ignore {
		return w.ResponseWriter.Write(b)
	}

	// The first Write implicitly establishes the 200 status, matching
	// net/http semantics. Reserving it here prevents a later WriteHeader
	// from replacing the status of bytes the handler has already written.
	// It is only recorded on the wrapper; the underlying writer is touched
	// when the encoding decision is committed.
	if w.code == 0 && !w.headerSent {
		w.code = http.StatusOK
	}

	// Save the write into a buffer for later use in GZIP responseWriter (if content is long enough) or at close with regular responseWriter.
	// On the first write, w.buf changes from nil to a valid slice
	w.buf = append(w.buf, b...)

	// Gzip was chosen at an earlier commit (an explicit Flush, or a
	// zero-length write that crossed a declared Content-Length) but the
	// encoder had not been created because there were no bytes yet.
	// Activate it now with everything buffered.
	if w.gzipPending {
		if err := w.activateGzip(); err != nil {
			return 0, err
		}
		return len(b), nil
	}

	// HEAD and 204/304 must never carry a gzip entity or footer. Commit the
	// plain path as soon as the method/status is known.
	if w.plainRequired() {
		if err := w.startPlain(); err != nil {
			return 0, err
		}
		return len(b), nil
	}

	var (
		cl, _ = strconv.Atoi(w.Header().Get(contentLength))
		ct    = w.Header().Get(contentType)
		ce    = w.Header().Get(contentEncoding)
	)
	// Only continue if they didn't already choose an encoding or a known unhandled content length or type.
	if ce == "" && (cl == 0 || cl >= w.minSize) && (ct == "" || handleContentType(w.contentTypes, ct)) {
		// If the current buffer is less than minSize and a Content-Length isn't set, then wait until we have more data.
		if len(w.buf) < w.minSize && cl == 0 {
			return len(b), nil
		}
		// If the Content-Length is larger than minSize or the current buffer is larger than minSize, then continue.
		if cl >= w.minSize || len(w.buf) >= w.minSize {
			// If a Content-Type wasn't specified, infer it from the current buffer.
			if ct == "" {
				ct = http.DetectContentType(w.buf)
				w.Header().Set(contentType, ct)
			}
			// If the Content-Type is acceptable to GZIP, initialize the GZIP writer.
			if handleContentType(w.contentTypes, ct) {
				if err := w.startGzip(); err != nil {
					return 0, err
				}
				return len(b), nil
			}
		}
	}
	// If we got here, we should not GZIP this response.
	if err := w.startPlain(); err != nil {
		return 0, err
	}
	return len(b), nil
}

// plainRequired reports whether the response must bypass compression based
// on the request method or the final status already recorded.
func (w *GzipResponseWriter) plainRequired() bool {
	if w.method == http.MethodHead {
		return true
	}
	switch w.code {
	case http.StatusNoContent, http.StatusNotModified:
		return true
	}
	return false
}

// isInformationalStatus reports whether code is a 1xx informational status,
// such as 103 Early Hints.
func isInformationalStatus(code int) bool {
	return code >= 100 && code < 200
}

// startGzip locks the response into the gzip path: it advertises gzip,
// commits the final status headers and feeds any buffered bytes into a
// pooled gzip writer. When there are no bytes yet the encoder is not
// created, so an empty decision never writes a gzip header or footer by
// itself; the first later byte activates the writer via activateGzip.
func (w *GzipResponseWriter) startGzip() error {
	// Set the GZIP header.
	w.Header().Set(contentEncoding, "gzip")

	// if the Content-Length is already set, then calls to Write on gzip
	// will fail to set the Content-Length header since its already set
	// See: https://github.com/golang/go/issues/14975.
	w.Header().Del(contentLength)

	// Commit the final status and headers to the underlying writer once.
	w.forwardFinalHeader()

	// Initialize and flush the buffer into the gzip response if there are any bytes.
	if len(w.buf) > 0 {
		return w.activateGzip()
	}
	// No entity bytes yet: keep the gzip decision locked but defer encoder
	// creation until the first byte or Close.
	w.gzipPending = true
	return nil
}

// activateGzip grabs a gzip writer from the pool, binds it to the underlying
// ResponseWriter and writes the currently buffered bytes through it.
func (w *GzipResponseWriter) activateGzip() error {
	w.gzipPending = false

	// Initialize the GZIP response.
	w.init()

	wrote := len(w.buf)
	n, err := w.gw.Write(w.buf)
	w.buf = nil

	// This should never happen (per io.Writer docs), but if the write didn't
	// accept the entire buffer but returned no specific error, we have no clue
	// what's going on, so abort just to be safe.
	if err == nil && n < wrote {
		err = io.ErrShortWrite
	}
	return err
}

// forwardFinalHeader sends the saved final status (or 200 when the handler
// never called WriteHeader) to the underlying ResponseWriter exactly once.
func (w *GzipResponseWriter) forwardFinalHeader() {
	if w.headerSent {
		return
	}
	code := w.code
	if code == 0 {
		code = http.StatusOK
	}
	w.ResponseWriter.WriteHeader(code)
	// Ensure that no other WriteHeader's happen.
	w.code = 0
	w.headerSent = true
}

// startPlain writes sent bytes and buffer the underlying ResponseWriter without gzip.
func (w *GzipResponseWriter) startPlain() error {
	// Forward an explicitly saved status. Unlike forwardFinalHeader this does
	// not invent a 200: Close on a writer the handler never touched must not
	// commit anything to the underlying ResponseWriter.
	if w.code != 0 {
		w.ResponseWriter.WriteHeader(w.code)
		// Ensure that no other WriteHeader's happen.
		w.code = 0
	}
	w.headerSent = true
	w.ignore = true
	// If Write was never called then don't call Write on the underlying ResponseWriter.
	if w.buf == nil {
		return nil
	}
	wrote := len(w.buf)
	n, err := w.ResponseWriter.Write(w.buf)
	w.buf = nil
	// This should never happen (per io.Writer docs), but if the write didn't
	// accept the entire buffer but returned no specific error, we have no clue
	// what's going on, so abort just to be safe.
	if err == nil && n < wrote {
		err = io.ErrShortWrite
	}
	return err
}

// WriteHeader just saves the response code until the final header is committed
// (at the encoding decision, an explicit Flush or Close). Informational 1xx
// statuses such as 103 Early Hints are forwarded immediately: they are not the
// final response and must not create a gzip stream. The first final status
// wins, following net/http semantics.
func (w *GzipResponseWriter) WriteHeader(code int) {
	if isInformationalStatus(code) {
		w.ResponseWriter.WriteHeader(code)
		return
	}
	if w.code != 0 || w.headerSent {
		return
	}
	w.code = code
}

// init graps a new gzip writer from the gzipWriterPool and writes the correct
// content encoding header.
func (w *GzipResponseWriter) init() {
	// Bytes written during ServeHTTP are redirected to this gzip writer
	// before being written to the underlying response.
	gzw := gzipWriterPools[w.index].Get().(*gzip.Writer)
	gzw.Reset(w.ResponseWriter)
	w.gw = gzw
}

// Close will close the gzip.Writer and will put it back in the gzipWriterPool.
// It is idempotent: an explicit Close from the handler followed by the
// middleware's deferred Close finalizes the response exactly once. The pooled
// encoder is returned even when closing or writing to the underlying writer
// failed; gzip.Writer.Reset reinitializes its state (including any sticky
// error) before the next request reuses it.
func (w *GzipResponseWriter) Close() error {
	if w.closed {
		return nil
	}
	w.closed = true

	if w.gw != nil {
		err := w.gw.Close()
		gzipWriterPools[w.index].Put(w.gw)
		w.gw = nil
		return err
	}

	if w.ignore || w.gzipPending {
		// Plain mode already flushed its buffer; or gzip was chosen but no
		// entity bytes were ever encoded, so there is no gzip stream or
		// footer to close and no pooled writer to return.
		w.gzipPending = false
		return nil
	}

	// GZIP not triggered yet, write out regular response.
	if w.code == 0 && len(w.buf) == 0 {
		// The handler never wrote a status or any bytes. Leave the underlying
		// ResponseWriter untouched so enclosing middleware can still set the
		// status (e.g. TestDontWriteWhenNotWrittenTo).
		return nil
	}

	// Returns the error if any at write.
	err := w.startPlain()
	if err != nil {
		err = fmt.Errorf("gziphandler: write to regular responseWriter at close gets error: %q", err.Error())
	}
	return err
}

// Flush flushes any buffered data.
//
// If the encoding decision has not been made yet, the Flush is an explicit
// commit: the bytes already buffered are sent immediately and the response
// is locked to plain or gzip based on the headers known at this instant
// (Content-Type, the request's Accept-Encoding and any existing
// Content-Encoding), together with the request method and final status.
// MinSize is not re-applied at this commit point: an explicit flush means
// the current data must go out now, and the decision cannot be revisited
// because of later write sizes. When no bytes have been written, the final
// response headers are still committed and flushed so the client receives
// them promptly.
//
// It then flushes the underlying *gzip.Writer (when active) and the
// underlying http.ResponseWriter if it is an http.Flusher. This makes
// GzipResponseWriter an http.Flusher.
func (w *GzipResponseWriter) Flush() {
	if w.gw != nil {
		// Push any pending compressed data. The error, if the underlying
		// writer failed, is retained by the gzip.Writer and returned by
		// Close; the encoder is still returned to the pool there.
		_ = w.gw.Flush()
	} else if !w.ignore && !w.gzipPending {
		// Undecided: lock the encoding decision and send the buffered data.
		// Flush has no error result, so a commit/write failure surfaces on
		// the next Write or on Close; pool return is handled by Close.
		_ = w.commitFlush()
	}

	if fw, ok := w.ResponseWriter.(http.Flusher); ok {
		fw.Flush()
	}
}

// commitFlush performs the one-time encoding decision forced by Flush and
// commits the already buffered bytes accordingly.
func (w *GzipResponseWriter) commitFlush() error {
	// If a Content-Type wasn't declared, infer it from the buffered entity
	// bytes, matching the Write threshold path.
	if w.Header().Get(contentType) == "" && len(w.buf) > 0 {
		w.Header().Set(contentType, http.DetectContentType(w.buf))
	}

	if w.compressionAllowed() {
		return w.startGzip()
	}

	// Plain commit: make sure the final status is sent even when the handler
	// never called WriteHeader (a Flush with no preceding WriteHeader).
	if w.code == 0 && !w.headerSent {
		w.code = http.StatusOK
	}
	return w.startPlain()
}

// compressionAllowed evaluates content negotiation and response properties
// for the current commit. It only reads state; callers lock the choice by
// transitioning the writer to plain or gzip.
func (w *GzipResponseWriter) compressionAllowed() bool {
	// The handler already chose a content encoding (for example
	// pre-compressed bytes): pass through unchanged.
	if w.Header().Get(contentEncoding) != "" {
		return false
	}
	// The request did not negotiate gzip. The middleware normally does not
	// even install this writer in that case.
	if !w.gzipAccepted() {
		return false
	}
	// HEAD has no entity body; 204 and 304 have no body and must not receive
	// a gzip stream or footer.
	if w.method == http.MethodHead || w.plainRequired() {
		return false
	}
	// Honor a configured Content-Type allowlist. An empty Content-Type with
	// no buffered bytes is left to the default (all types accepted).
	ct := w.Header().Get(contentType)
	if ct != "" && !handleContentType(w.contentTypes, ct) {
		return false
	}
	return true
}

// gzipAccepted reports whether the request Accept-Encoding allows gzip with
// a positive quality value. A writer constructed without request context
// keeps the historical behavior of assuming gzip is available; the
// middleware always populates acceptEncodingHeader from the request.
func (w *GzipResponseWriter) gzipAccepted() bool {
	if w.acceptEncodingHeader == "" {
		return true
	}
	codings, _ := parseEncodings(w.acceptEncodingHeader)
	return codings["gzip"] > 0.0
}

// Hijack implements http.Hijacker. If the underlying ResponseWriter is a
// Hijacker, its Hijack method is returned. Otherwise an error is returned.
func (w *GzipResponseWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	if hj, ok := w.ResponseWriter.(http.Hijacker); ok {
		return hj.Hijack()
	}
	return nil, nil, fmt.Errorf("http.Hijacker interface is not supported")
}

// verify optional interface implementations
var (
	_ http.Hijacker = &GzipResponseWriter{}
	_ http.Flusher  = &GzipResponseWriter{}
	_ io.Closer     = &GzipResponseWriter{}
)

// MustNewGzipLevelHandler behaves just like NewGzipLevelHandler except that in
// an error case it panics rather than returning an error.
func MustNewGzipLevelHandler(level int) func(http.Handler) http.Handler {
	wrap, err := NewGzipLevelHandler(level)
	if err != nil {
		panic(err)
	}
	return wrap
}

// NewGzipLevelHandler returns a wrapper function (often known as middleware)
// which can be used to wrap an HTTP handler to transparently gzip the response
// body if the client supports it (via the Accept-Encoding header). Responses will
// be encoded at the given gzip compression level. An error will be returned only
// if an invalid gzip compression level is given, so if one can ensure the level
// is valid, the returned error can be safely ignored.
func NewGzipLevelHandler(level int) (func(http.Handler) http.Handler, error) {
	return NewGzipLevelAndMinSize(level, DefaultMinSize)
}

// NewGzipLevelAndMinSize behave as NewGzipLevelHandler except it let the caller
// specify the minimum size before compression.
func NewGzipLevelAndMinSize(level, minSize int) (func(http.Handler) http.Handler, error) {
	return GzipHandlerWithOpts(CompressionLevel(level), MinSize(minSize))
}

func GzipHandlerWithOpts(opts ...option) (func(http.Handler) http.Handler, error) {
	c := &config{
		level:   gzip.DefaultCompression,
		minSize: DefaultMinSize,
	}

	for _, o := range opts {
		o(c)
	}

	if err := c.validate(); err != nil {
		return nil, err
	}

	return func(h http.Handler) http.Handler {
		index := poolIndex(c.level)

		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			w.Header().Add(vary, acceptEncoding)
			if acceptsGzip(r) {
				gw := &GzipResponseWriter{
					ResponseWriter:       w,
					index:                index,
					minSize:              c.minSize,
					contentTypes:         c.contentTypes,
					method:               r.Method,
					acceptEncodingHeader: r.Header.Get(acceptEncoding),
				}
				defer gw.Close()

				if _, ok := w.(http.CloseNotifier); ok {
					gwcn := GzipResponseWriterWithCloseNotify{gw}
					h.ServeHTTP(gwcn, r)
				} else {
					h.ServeHTTP(gw, r)
				}

			} else {
				h.ServeHTTP(w, r)
			}
		})
	}, nil
}

// Parsed representation of one of the inputs to ContentTypes.
// See https://golang.org/pkg/mime/#ParseMediaType
type parsedContentType struct {
	mediaType string
	params    map[string]string
}

// equals returns whether this content type matches another content type.
func (pct parsedContentType) equals(mediaType string, params map[string]string) bool {
	if pct.mediaType != mediaType {
		return false
	}
	// if pct has no params, don't care about other's params
	if len(pct.params) == 0 {
		return true
	}

	// if pct has any params, they must be identical to other's.
	if len(pct.params) != len(params) {
		return false
	}
	for k, v := range pct.params {
		if w, ok := params[k]; !ok || v != w {
			return false
		}
	}
	return true
}

// Used for functional configuration.
type config struct {
	minSize      int
	level        int
	contentTypes []parsedContentType
}

func (c *config) validate() error {
	if c.level != gzip.DefaultCompression && (c.level < gzip.BestSpeed || c.level > gzip.BestCompression) {
		return fmt.Errorf("invalid compression level requested: %d", c.level)
	}

	if c.minSize < 0 {
		return fmt.Errorf("minimum size must be more than zero")
	}

	return nil
}

type option func(c *config)

func MinSize(size int) option {
	return func(c *config) {
		c.minSize = size
	}
}

func CompressionLevel(level int) option {
	return func(c *config) {
		c.level = level
	}
}

// ContentTypes specifies a list of content types to compare
// the Content-Type header to before compressing. If none
// match, the response will be returned as-is.
//
// Content types are compared in a case-insensitive, whitespace-ignored
// manner.
//
// A MIME type without any other directive will match a content type
// that has the same MIME type, regardless of that content type's other
// directives. I.e., "text/html" will match both "text/html" and
// "text/html; charset=utf-8".
//
// A MIME type with any other directive will only match a content type
// that has the same MIME type and other directives. I.e.,
// "text/html; charset=utf-8" will only match "text/html; charset=utf-8".
//
// By default, responses are gzipped regardless of
// Content-Type.
func ContentTypes(types []string) option {
	return func(c *config) {
		c.contentTypes = []parsedContentType{}
		for _, v := range types {
			mediaType, params, err := mime.ParseMediaType(v)
			if err == nil {
				c.contentTypes = append(c.contentTypes, parsedContentType{mediaType, params})
			}
		}
	}
}

// GzipHandler wraps an HTTP handler, to transparently gzip the response body if
// the client supports it (via the Accept-Encoding header). This will compress at
// the default compression level.
func GzipHandler(h http.Handler) http.Handler {
	wrapper, _ := NewGzipLevelHandler(gzip.DefaultCompression)
	return wrapper(h)
}

// acceptsGzip returns true if the given HTTP request indicates that it will
// accept a gzipped response.
func acceptsGzip(r *http.Request) bool {
	acceptedEncodings, _ := parseEncodings(r.Header.Get(acceptEncoding))
	return acceptedEncodings["gzip"] > 0.0
}

// returns true if we've been configured to compress the specific content type.
func handleContentType(contentTypes []parsedContentType, ct string) bool {
	// If contentTypes is empty we handle all content types.
	if len(contentTypes) == 0 {
		return true
	}

	mediaType, params, err := mime.ParseMediaType(ct)
	if err != nil {
		return false
	}

	for _, c := range contentTypes {
		if c.equals(mediaType, params) {
			return true
		}
	}

	return false
}

// parseEncodings attempts to parse a list of codings, per RFC 2616, as might
// appear in an Accept-Encoding header. It returns a map of content-codings to
// quality values, and an error containing the errors encountered. It's probably
// safe to ignore those, because silently ignoring errors is how the internet
// works.
//
// See: http://tools.ietf.org/html/rfc2616#section-14.3.
func parseEncodings(s string) (codings, error) {
	c := make(codings)
	var e []string

	for _, ss := range strings.Split(s, ",") {
		coding, qvalue, err := parseCoding(ss)

		if err != nil {
			e = append(e, err.Error())
		} else {
			c[coding] = qvalue
		}
	}

	// TODO (adammck): Use a proper multi-error struct, so the individual errors
	//                 can be extracted if anyone cares.
	if len(e) > 0 {
		return c, fmt.Errorf("errors while parsing encodings: %s", strings.Join(e, ", "))
	}

	return c, nil
}

// parseCoding parses a single conding (content-coding with an optional qvalue),
// as might appear in an Accept-Encoding header. It attempts to forgive minor
// formatting errors.
func parseCoding(s string) (coding string, qvalue float64, err error) {
	for n, part := range strings.Split(s, ";") {
		part = strings.TrimSpace(part)
		qvalue = DefaultQValue

		if n == 0 {
			coding = strings.ToLower(part)
		} else if strings.HasPrefix(part, "q=") {
			qvalue, err = strconv.ParseFloat(strings.TrimPrefix(part, "q="), 64)

			if qvalue < 0.0 {
				qvalue = 0.0
			} else if qvalue > 1.0 {
				qvalue = 1.0
			}
		}
	}

	if coding == "" {
		err = fmt.Errorf("empty content-coding")
	}

	return
}
