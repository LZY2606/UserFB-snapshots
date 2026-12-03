package nosurf

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"net/http"
	"os"
	"strings"
)

// Default resource limits for the opt-in streaming multipart token scan.
//
// The scanned prefix of the request body is spooled so that, after the token
// has been found, the application can still read the exact original byte
// stream through [http.Request.MultipartReader]. The first
// [DefaultMultipartTokenMaxMemory] bytes are kept in memory; anything beyond
// that is spilled to a temporary file capped by
// [DefaultMultipartTokenMaxTempFile]. The total number of body bytes the
// scanner may consume is capped by [DefaultMultipartTokenScanBudget].
const (
	// DefaultMultipartTokenMaxMemory is the default maximum number of
	// scanned prefix bytes kept in RAM.
	DefaultMultipartTokenMaxMemory int64 = 1 << 20 // 1 MiB

	// DefaultMultipartTokenMaxTempFile is the default maximum size in bytes
	// of the temporary spill file.
	DefaultMultipartTokenMaxTempFile int64 = 16 << 20 // 16 MiB

	// DefaultMultipartTokenScanBudget is the default maximum number of
	// request body bytes the scanner may consume while looking for the
	// token field. It equals the memory tier plus the temp-file tier, i.e.
	// the largest spooled prefix the two tiers can hold together.
	DefaultMultipartTokenScanBudget int64 = DefaultMultipartTokenMaxMemory + DefaultMultipartTokenMaxTempFile

	// DefaultMultipartTokenMaxFieldValue is the default maximum size of a
	// single CSRF token field value. The masked token is 64 raw bytes and
	// its base64 encoding is 88 characters, so 4 KiB is generous.
	DefaultMultipartTokenMaxFieldValue int64 = 4 << 10
)

// Errors returned by the bounded streaming multipart token extraction.
// They are also used as the failure reason (see [Reason]) when the request
// is rejected, so callers can match them with [errors.Is].
var (
	// ErrMultipartScanBudget is returned when scanning for the token field
	// would consume more than the configured scan budget. The request is
	// rejected and the business handler is never invoked.
	ErrMultipartScanBudget = errors.New("nosurf: multipart token scan exceeded the configured scan budget")

	// ErrMultipartSpoolLimit is returned when the scanned prefix would grow
	// beyond the configured in-memory or temporary-file limit.
	ErrMultipartSpoolLimit = errors.New("nosurf: multipart token scan exceeded the configured spool size limit")

	// ErrMultipartBoundary is returned when the multipart Content-Type
	// carries no usable boundary (or the boundary is otherwise invalid).
	ErrMultipartBoundary = errors.New("nosurf: invalid multipart boundary")

	// ErrMultipartMalformed is returned when the request body is not a
	// well-formed multipart/form-data stream.
	ErrMultipartMalformed = errors.New("nosurf: malformed multipart/form-data request body")

	// ErrMultipartTokenTooLarge is returned when the CSRF token field value
	// exceeds the configured maximum size.
	ErrMultipartTokenTooLarge = errors.New("nosurf: multipart CSRF token field is too large")
)

// MultipartTokenLimits configures the explicitly opt-in, bounded streaming
// extraction of the CSRF token from multipart/form-data request bodies,
// enabled via [CSRFHandler.EnableStreamingMultipartToken].
//
// All zero values are replaced by the Default* constants. The limits are
// deliberately small by default: the scan only needs to locate one small
// text field, and every scanned byte is spooled for replay to the
// application handler.
type MultipartTokenLimits struct {
	// TempDir is the directory in which spill files are created.
	// An empty string means [os.TempDir] (which honors TMPDIR on Unix).
	TempDir string

	// MaxMemoryBytes is the maximum number of scanned prefix bytes kept
	// in memory. Once the prefix grows beyond this, the remaining bytes
	// are written to a temporary file.
	MaxMemoryBytes int64

	// MaxTempFileBytes is the maximum number of bytes written to the
	// temporary spill file (the part of the prefix that did not fit in
	// memory).
	MaxTempFileBytes int64

	// MaxScanBytes is the total number of request body bytes the scanner
	// is allowed to consume, counting both the memory and the temp-file
	// tiers. When the budget is exhausted before the token field is found,
	// the request fails with [ErrMultipartScanBudget].
	MaxScanBytes int64

	// MaxTokenValueBytes is the maximum accepted length of the token
	// field value.
	MaxTokenValueBytes int64
}

func (l MultipartTokenLimits) normalized() MultipartTokenLimits {
	if l.MaxMemoryBytes <= 0 {
		l.MaxMemoryBytes = DefaultMultipartTokenMaxMemory
	}
	if l.MaxTempFileBytes <= 0 {
		l.MaxTempFileBytes = DefaultMultipartTokenMaxTempFile
	}
	if l.MaxScanBytes <= 0 {
		l.MaxScanBytes = l.MaxMemoryBytes + l.MaxTempFileBytes
	}
	if l.MaxTokenValueBytes <= 0 {
		l.MaxTokenValueBytes = DefaultMultipartTokenMaxFieldValue
	}
	return l
}

// EnableStreamingMultipartToken turns on the opt-in streaming multipart
// token extraction mode.
//
// In the default mode the token is extracted with
// [http.Request.PostFormValue], which parses the entire multipart body
// (buffering parts in memory and spilling the rest to temporary files)
// before the wrapped handler runs. That prevents the application from
// streaming file uploads with [http.Request.MultipartReader].
//
// In streaming mode the behavior is:
//
//   - If the request carries a non-empty [HeaderName] header, its value is
//     used and the request body is never read.
//   - application/x-www-form-urlencoded (and all other non-multipart)
//     requests keep using the original PostFormValue-based extraction.
//   - multipart/form-data requests without a token header are scanned
//     incrementally with [mime/multipart.Reader]. Skipped file parts are
//     discarded as a stream; the token field may appear after one or more
//     file parts.
//   - Every byte consumed from the original body is recorded in a bounded
//     spool (memory up to MaxMemoryBytes, then a temporary file capped by
//     MaxTempFileBytes). After a successful scan the request Body is
//     replaced with a replay reader that yields the exact original byte
//     stream — original boundary and all unread file content included —
//     and ContentLength and Content-Type are left untouched. The wrapped
//     handler can therefore call [http.Request.MultipartReader] and stream
//     the upload itself.
//   - Exceeding MaxScanBytes, MaxTempFileBytes or MaxTokenValueBytes, an
//     invalid boundary, a malformed body or a read error (including
//     request cancellation) aborts the request with a clear wrapped error
//     as the failure reason; the business handler is not invoked and all
//     spool files are removed.
//   - Spool files are also removed after a successful verification, once
//     the wrapped handler returns — including when it panics.
//
// The same-origin checks and the urlencoded form handling are unchanged.
func (h *CSRFHandler) EnableStreamingMultipartToken(limits MultipartTokenLimits) {
	cfg := limits.normalized()
	h.multipartLimits = &cfg
}

// extractSentToken extracts the (base64-decoded) sent CSRF token from r.
//
// The returned scan is non-nil exactly when a multipart scan was started;
// the caller must call scan.close() when the request is finished (a defer
// in [CSRFHandler.ServeHTTP] does so, which also covers handler panics).
// When scan is non-nil and err is nil, the caller must replace r.Body with
// scan.replayBody() before invoking the success handler.
func (h *CSRFHandler) extractSentToken(r *http.Request) (sentToken []byte, scan *multipartTokenScan, err error) {
	// The header always takes precedence. Reading the header never touches
	// the body, so a request with a token header causes zero body reads.
	if headerToken := r.Header.Get(HeaderName); headerToken != "" {
		return b64decode(headerToken), nil, nil
	}

	if h.multipartLimits != nil && r.MultipartForm == nil && shouldScanMultipartContentType(r.Header.Get("Content-Type")) {
		return scanMultipartToken(r, *h.multipartLimits)
	}

	// Default/legacy path: PostFormValue (which parses urlencoded forms and
	// multipart forms via ParseMultipartForm) and the already-parsed
	// MultipartForm fallback. Behavior is unchanged when streaming mode
	// is disabled.
	return extractToken(r), nil, nil
}

// shouldScanMultipartContentType reports whether the Content-Type header
// should be handled by the streaming multipart scanner. Valid
// multipart/form-data headers match directly; a header that claims
// multipart/form-data but has malformed parameters (for example an empty
// boundary) is also routed to the scanner so it can return a precise
// boundary error instead of a generic token failure.
func shouldScanMultipartContentType(contentType string) bool {
	mediaType, _, err := mime.ParseMediaType(contentType)
	if err == nil {
		return mediaType == "multipart/form-data"
	}
	return strings.HasPrefix(strings.ToLower(strings.TrimSpace(contentType)), "multipart/form-data")
}

// multipartTokenScan owns the spool of the scanned request prefix and the
// original request body so that the exact stream can be replayed.
type multipartTokenScan struct {
	originalBody io.ReadCloser
	spool        *prefixSpool
	tee          *budgetSpoolReader
}

// replayBody returns a ReadCloser that reproduces the original request body
// byte-for-byte: first the spooled prefix (in-memory bytes followed by the
// spill file), then whatever remains unread in the original body.
func (s *multipartTokenScan) replayBody() io.ReadCloser {
	var prefix io.Reader = s.spool.replayReader()
	return &replayRequestBody{reader: io.MultiReader(prefix, s.originalBody)}
}

// close releases the spill file and removes it from disk. It is safe to
// call more than once and when no spill file was created.
func (s *multipartTokenScan) close() error {
	if s.spool == nil {
		return nil
	}
	return s.spool.close()
}

type replayRequestBody struct {
	reader io.Reader
}

func (b *replayRequestBody) Read(p []byte) (int, error) {
	return b.reader.Read(p)
}

// Close implements io.ReadCloser. The underlying original body is owned by
// the HTTP server (or the test) and the spool lifecycle is handled by
// [multipartTokenScan.close], so this is a no-op.
func (b *replayRequestBody) Close() error {
	return nil
}

// prefixSpool stores every byte of the scanned prefix in two tiers:
// at most memCap bytes in memory (mem), and the remainder in a temporary
// file (file) capped at fileCap bytes.
type prefixSpool struct {
	dir     string
	memCap  int64
	fileCap int64

	mem     bytes.Buffer
	memFull bool

	file      *os.File
	fileBytes int64
}

func newPrefixSpool(dir string, memCap, fileCap int64) *prefixSpool {
	return &prefixSpool{
		dir:     dir,
		memCap:  memCap,
		fileCap: fileCap,
	}
}

// Write implements io.Writer. It never retains more than memCap bytes in
// memory and never lets the spill file grow beyond fileCap.
func (s *prefixSpool) Write(p []byte) (int, error) {
	if !s.memFull {
		room := s.memCap - int64(s.mem.Len())
		if int64(len(p)) <= room {
			return s.mem.Write(p)
		}

		// Fill the memory tier up to its cap.
		if room > 0 {
			if _, err := s.mem.Write(p[:room]); err != nil {
				return 0, err
			}
			p = p[room:]
		}
		s.memFull = true
	}

	if s.file == nil {
		f, err := os.CreateTemp(s.dir, "nosurf-multipart-token-*.tmp")
		if err != nil {
			return 0, fmt.Errorf("nosurf: cannot create multipart token spool file: %w", err)
		}
		s.file = f
	}

	if s.fileBytes+int64(len(p)) > s.fileCap {
		return 0, fmt.Errorf("%w: spill file would exceed %d bytes", ErrMultipartSpoolLimit, s.fileCap)
	}

	n, err := s.file.Write(p)
	s.fileBytes += int64(n)
	return n, err
}

// replayReader returns a reader over the complete spooled prefix. After a
// spill the file offset is reset to zero.
func (s *prefixSpool) replayReader() io.Reader {
	memReader := bytes.NewReader(s.mem.Bytes())
	if s.file == nil {
		return memReader
	}
	if _, err := s.file.Seek(0, io.SeekStart); err != nil {
		return io.MultiReader(memReader, &spoolSeekError{err: err})
	}
	return io.MultiReader(memReader, s.file)
}

// close closes and removes the spill file.
func (s *prefixSpool) close() error {
	if s.file == nil {
		return nil
	}
	name := s.file.Name()
	closeErr := s.file.Close()
	removeErr := os.Remove(name)
	if closeErr != nil {
		return closeErr
	}
	return removeErr
}

type spoolSeekError struct {
	err error
}

func (e *spoolSeekError) Read([]byte) (int, error) { return 0, e.err }

// budgetSpoolReader sits between the original request body and the
// multipart reader. Every byte returned by the underlying body is counted
// against the scan budget and copied into the spool, so the spool captures
// exactly the bytes the multipart parser pulled (including its internal
// read-ahead). Reads are capped to the remaining budget, which makes the
// boundary exact: the underlying stream is never read past MaxScanBytes.
type budgetSpoolReader struct {
	underlying io.Reader
	spool      *prefixSpool
	budget     int64
	consumed   int64
}

func (r *budgetSpoolReader) Read(p []byte) (int, error) {
	if r.consumed >= r.budget {
		return 0, fmt.Errorf("%w: limit is %d bytes", ErrMultipartScanBudget, r.budget)
	}

	remaining := r.budget - r.consumed
	if int64(len(p)) > remaining {
		p = p[:remaining]
	}

	n, err := r.underlying.Read(p)
	if n > 0 {
		r.consumed += int64(n)
		if _, werr := r.spool.Write(p[:n]); werr != nil {
			return n, werr
		}
	}
	return n, err
}

// scanMultipartToken streams r.Body as multipart/form-data until it finds
// the non-file FormFieldName field. It returns the base64-decoded token
// bytes and a scan handle carrying the replay spool.
func scanMultipartToken(r *http.Request, cfg MultipartTokenLimits) ([]byte, *multipartTokenScan, error) {
	if r.Body == nil {
		r.Body = http.NoBody
	}
	scan := &multipartTokenScan{
		originalBody: r.Body,
		spool:        newPrefixSpool(cfg.TempDir, cfg.MaxMemoryBytes, cfg.MaxTempFileBytes),
	}

	mediaType, params, parseErr := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if mediaType != "multipart/form-data" {
		if parseErr != nil && strings.HasPrefix(strings.ToLower(strings.TrimSpace(r.Header.Get("Content-Type"))), "multipart/form-data") {
			return nil, scan, fmt.Errorf("%w: parsing Content-Type: %w", ErrMultipartBoundary, parseErr)
		}
		return nil, scan, fmt.Errorf("%w: Content-Type is %q, want multipart/form-data",
			ErrMultipartMalformed, r.Header.Get("Content-Type"))
	}
	boundary := strings.TrimSpace(params["boundary"])
	if boundary == "" {
		if parseErr != nil {
			return nil, scan, fmt.Errorf("%w: %w", ErrMultipartBoundary, parseErr)
		}
		return nil, scan, fmt.Errorf("%w: Content-Type has no boundary parameter", ErrMultipartBoundary)
	}

	tee := &budgetSpoolReader{
		underlying: r.Body,
		spool:      scan.spool,
		budget:     cfg.MaxScanBytes,
	}
	scan.tee = tee

	mr := multipart.NewReader(tee, boundary)
	for {
		part, err := mr.NextPart()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			if isScanLimitError(err) {
				return nil, scan, err
			}
			return nil, scan, fmt.Errorf("%w: reading multipart parts: %w", ErrMultipartMalformed, err)
		}

		// Only a real form field carries the token. A part that happens to
		// be named csrf_token but includes a filename is a file upload and
		// is skipped, matching Request.PostFormValue semantics.
		if part.FormName() == FormFieldName && part.FileName() == "" {
			value, err := readBoundedTokenField(part, cfg.MaxTokenValueBytes)
			if err != nil {
				return nil, scan, err
			}
			return b64decode(string(value)), scan, nil
		}

		// Stream-discard the skipped part's content. Draining through the
		// tee both advances the multipart iterator and records the bytes
		// for replay.
		if _, err := io.Copy(io.Discard, part); err != nil {
			if isScanLimitError(err) {
				return nil, scan, err
			}
			return nil, scan, fmt.Errorf("%w: skipping multipart part %q: %w",
				ErrMultipartMalformed, part.FormName(), err)
		}
		_ = part.Close()
	}

	// The token field was not present. Returning an empty token lets the
	// usual verifyToken() path reject the request with ErrBadToken; the
	// scan handle is still returned so the spool is closed uniformly.
	return nil, scan, nil
}

func isScanLimitError(err error) bool {
	return errors.Is(err, ErrMultipartScanBudget) || errors.Is(err, ErrMultipartSpoolLimit) ||
		errors.Is(err, ErrMultipartTokenTooLarge)
}

// readBoundedTokenField reads at most maxValue+1 bytes of the token part and
// rejects values larger than maxValue.
func readBoundedTokenField(part *multipart.Part, maxValue int64) ([]byte, error) {
	value, err := io.ReadAll(io.LimitReader(part, maxValue+1))
	if err != nil {
		return nil, fmt.Errorf("%w: reading token field: %w", ErrMultipartMalformed, err)
	}
	if int64(len(value)) > maxValue {
		return nil, fmt.Errorf("%w: field %q is longer than %d bytes",
			ErrMultipartTokenTooLarge, FormFieldName, maxValue)
	}
	return value, nil
}
