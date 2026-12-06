package handler

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/ast"
)

// ErrUploadClosed is returned by Upload.Open and by reads on an Upload reader
// after the owning request has ended or its context was cancelled. It is
// stable so callers can detect it with errors.Is.
var ErrUploadClosed = errors.New("handler: upload is no longer available (request ended or context cancelled)")

// UploadConfig enables the multipart/form-data GraphQL upload entry point on a
// Handler. It is opt-in: when Config.Uploads is nil the Handler behaves exactly
// as before (JSON, application/graphql, urlencoded and GET requests).
type UploadConfig struct {
	// TempDir is an already existing directory used to spool uploaded file
	// bodies as randomly named temporary files for the duration of one
	// request. The handler only creates and removes files it creates itself;
	// it never touches other entries in TempDir and never derives a path
	// from the client-supplied file name.
	TempDir string
}

// UploadType is the GraphQL scalar used for file upload arguments. Pass it as
// the type of an argument (or of an input-object/list field) and place
// *Upload values into the matching variables positions through the multipart
// map. The engine's normal variable validation and input/list coercion run
// unchanged: ParseValue accepts *Upload (and Upload) and returns it as-is.
var UploadType = graphql.NewScalar(graphql.ScalarConfig{
	Name:        "Upload",
	Description: "The `Upload` scalar represents a file uploaded as a multipart/form-data part. The value is only valid for the lifetime of the request that carried it.",
	Serialize: func(value interface{}) interface{} {
		switch u := value.(type) {
		case *Upload:
			return u
		case Upload:
			return &u
		default:
			return nil
		}
	},
	ParseValue: parseUploadScalarValue,
	ParseLiteral: func(valueAST ast.Value) interface{} {
		// Uploads can only arrive through multipart variables, never through
		// inline query literals.
		return nil
	},
})

func parseUploadScalarValue(value interface{}) interface{} {
	switch u := value.(type) {
	case *Upload:
		if u == nil {
			return nil
		}
		return u
	case Upload:
		return &u
	default:
		return nil
	}
}

// Upload is the runtime value placed at a mapped variables position. A single
// uploaded file produces one *Upload that may be referenced from several
// variable paths; every call to Open returns an independent cursor over the
// same spooled bytes without copying the file again.
type Upload struct {
	// Filename is the client-supplied file name from the part's
	// Content-Disposition header. It is metadata only and is never used to
	// build a server path.
	Filename string

	// ContentType is the raw Content-Type header value of the file part, or
	// the empty string when the part did not carry one.
	ContentType string

	// Size is the number of actual file body bytes spooled to disk.
	Size int64

	// path is the server-generated random temp file backing this upload.
	path string

	// session owns invalidation and cleanup for the request this Upload
	// belongs to.
	session *uploadSession
}

// Open returns a fresh ReadCloser positioned at the first byte of the
// uploaded file. Each call has its own cursor; closing one returned reader
// does not affect other readers or the shared temp file. The returned reader
// and the Upload itself stop working with ErrUploadClosed once the request
// finishes or its context is cancelled.
func (u *Upload) Open() (io.ReadCloser, error) {
	if u == nil || u.session == nil {
		return nil, ErrUploadClosed
	}
	return u.session.openReader(u)
}

// uploadSession tracks everything created for one multipart request so it can
// be invalidated on context cancellation and reaped when the handler returns.
type uploadSession struct {
	dir string

	mu      sync.Mutex
	closed  bool
	paths   []string
	readers map[*uploadReader]struct{}
}

func newUploadSession(dir string) *uploadSession {
	return &uploadSession{
		dir:     dir,
		readers: make(map[*uploadReader]struct{}),
	}
}

func (s *uploadSession) trackPath(path string) {
	s.mu.Lock()
	s.paths = append(s.paths, path)
	s.mu.Unlock()
}

// openReader hands out an independent cursor over the shared spool file. The
// closed check, os.Open and reader registration happen under the session lock
// so invalidation can never race with a newly handed-out handle.
func (s *uploadSession) openReader(u *Upload) (io.ReadCloser, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrUploadClosed
	}
	f, err := os.Open(u.path)
	if err != nil {
		return nil, err
	}
	r := &uploadReader{upload: u, file: f}
	s.readers[r] = struct{}{}
	return r, nil
}

func (s *uploadSession) isClosed() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.closed
}

// invalidate marks the request dead and closes every reader handed out so
// far. It is idempotent and safe to call from the context watcher and from
// the final cleanup.
func (s *uploadSession) invalidate() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.closed = true
	readers := make([]*uploadReader, 0, len(s.readers))
	for r := range s.readers {
		readers = append(readers, r)
	}
	s.mu.Unlock()

	for _, r := range readers {
		_ = r.Close()
	}
}

// cleanup invalidates live handles and removes only the temp files this
// request created.
func (s *uploadSession) cleanup() {
	s.invalidate()

	s.mu.Lock()
	paths := make([]string, len(s.paths))
	copy(paths, s.paths)
	s.readers = nil
	s.mu.Unlock()

	for _, path := range paths {
		_ = os.Remove(path)
	}
}

// watchContext cancels the session as soon as ctx is done and closes the
// request body to unblock a body read still in progress. The returned stop
// function terminates the watcher; it is safe to call multiple times.
func (s *uploadSession) watchContext(ctx context.Context, r *http.Request) func() {
	done := make(chan struct{})
	var once sync.Once
	stop := func() { once.Do(func() { close(done) }) }
	go func() {
		select {
		case <-ctx.Done():
			s.invalidate()
			if r != nil && r.Body != nil {
				_ = r.Body.Close()
			}
		case <-done:
		}
	}()
	return stop
}

// uploadReader is an independent cursor over one shared spool file.
type uploadReader struct {
	upload *Upload
	file   *os.File

	mu     sync.Mutex
	closed bool
}

func (r *uploadReader) Read(p []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()

	if r.closed || r.upload.session.isClosed() {
		return 0, ErrUploadClosed
	}
	n, err := r.file.Read(p)
	if err != nil && r.upload.session.isClosed() {
		// Invalidation closed the underlying file concurrently; report the
		// contract error rather than a raw "file already closed".
		return n, ErrUploadClosed
	}
	return n, err
}

func (r *uploadReader) Close() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return nil
	}
	r.closed = true
	return r.file.Close()
}

// isMultipartFormRequest reports whether the request carries a
// multipart/form-data body. Anything else keeps the legacy parsing path.
func isMultipartFormRequest(r *http.Request) bool {
	if r == nil {
		return false
	}
	mediaType, _, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if err != nil {
		return false
	}
	return strings.EqualFold(mediaType, "multipart/form-data")
}

// handleUploadRequest is the production multipart entry point used by both
// ServeHTTP (which supplies r.Context()) and ContextHandler with an explicit
// context.
func (h *Handler) handleUploadRequest(ctx context.Context, w http.ResponseWriter, r *http.Request) {
	tempDir := h.uploads.TempDir
	info, err := os.Stat(tempDir)
	if err != nil || !info.IsDir() {
		writeUploadFormError(w, http.StatusInternalServerError, errors.New("UploadConfig.TempDir is not an existing directory"))
		return
	}

	session := newUploadSession(tempDir)
	// Cleanup runs on every exit path, including panics unwinding through the
	// handler; we deliberately do not recover so panics keep propagating.
	defer session.cleanup()

	stopWatch := session.watchContext(ctx, r)
	defer stopWatch()

	opts, err := parseMultipartUpload(r, session)
	if err != nil {
		writeUploadFormError(w, http.StatusBadRequest, err)
		return
	}

	// From here on the variables tree contains *Upload values and goes
	// through the untouched graphql-go pipeline, including its variable
	// validation and nested input/list coercion.
	h.executeRequestOptions(ctx, w, r, opts)
}

func writeUploadFormError(w http.ResponseWriter, status int, err error) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_ = json.NewEncoder(w).Encode(map[string]interface{}{
		"errors": []map[string]string{{"message": err.Error()}},
	})
}

// operationsDocument is the single JSON object carried by the operations
// part. Variables are kept as generic JSON values so mapped null slots can
// be replaced with *Upload after the full correspondence check.
type operationsDocument struct {
	Query         string                 `json:"query"`
	OperationName string                 `json:"operationName"`
	Variables     map[string]interface{} `json:"variables"`
}

// parseMultipartUpload consumes the whole MIME body (requiring the closing
// boundary), spools every file part to a temp file as it arrives and only
// wires files into variables after operations, map and all parts have been
// validated against each other.
func parseMultipartUpload(r *http.Request, session *uploadSession) (*RequestOptions, error) {
	reader, err := r.MultipartReader()
	if err != nil {
		return nil, fmt.Errorf("invalid multipart/form-data request: %w", err)
	}

	var (
		operationsSeen bool
		mapSeen        bool
		operations     operationsDocument
		mapping        map[string][]string
		files          = make(map[string]*Upload)
	)

	for {
		part, err := reader.NextPart()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("reading multipart stream: %w", err)
		}

		fieldName := part.FormName()
		switch fieldName {
		case "operations":
			if operationsSeen {
				return nil, errors.New("operations field must appear exactly once")
			}
			operationsSeen = true
			data, err := io.ReadAll(part)
			if err != nil {
				return nil, fmt.Errorf("reading operations field: %w", err)
			}
			if err := decodeOperationsDocument(data, &operations); err != nil {
				return nil, err
			}
		case "map":
			if mapSeen {
				return nil, errors.New("map field must appear exactly once")
			}
			mapSeen = true
			data, err := io.ReadAll(part)
			if err != nil {
				return nil, fmt.Errorf("reading map field: %w", err)
			}
			if err := decodeMapDocument(data, &mapping); err != nil {
				return nil, err
			}
		default:
			if !partHasFilename(part) {
				return nil, fmt.Errorf("unexpected non-file form field %q", fieldName)
			}
			if _, duplicate := files[fieldName]; duplicate {
				return nil, fmt.Errorf("duplicate file field %q", fieldName)
			}
			upload, err := session.spoolPart(fieldName, part)
			if err != nil {
				return nil, err
			}
			files[fieldName] = upload
		}
	}

	if !operationsSeen {
		return nil, errors.New("missing operations field")
	}
	if !mapSeen {
		return nil, errors.New("missing map field")
	}
	if err := validateUploadCorrespondence(operations.Variables, mapping, files); err != nil {
		return nil, err
	}
	if err := applyUploadMapping(operations.Variables, mapping, files); err != nil {
		return nil, err
	}

	return &RequestOptions{
		Query:         operations.Query,
		Variables:     operations.Variables,
		OperationName: operations.OperationName,
	}, nil
}

func decodeOperationsDocument(data []byte, doc *operationsDocument) error {
	trimmed := bytes.TrimSpace(data)
	if len(trimmed) == 0 || trimmed[0] != '{' {
		return errors.New("operations must be a single JSON object")
	}
	if err := json.Unmarshal(trimmed, doc); err != nil {
		return fmt.Errorf("invalid operations JSON: %w", err)
	}
	return nil
}

func decodeMapDocument(data []byte, mapping *map[string][]string) error {
	trimmed := bytes.TrimSpace(data)
	if len(trimmed) == 0 || trimmed[0] != '{' {
		return errors.New("map must be a single JSON object")
	}
	if err := json.Unmarshal(trimmed, mapping); err != nil {
		return fmt.Errorf("invalid map JSON: %w", err)
	}
	if *mapping == nil {
		*mapping = map[string][]string{}
	}
	return nil
}

func partHasFilename(part *multipart.Part) bool {
	_, params, err := mime.ParseMediaType(part.Header.Get("Content-Disposition"))
	if err != nil {
		return false
	}
	_, ok := params["filename"]
	return ok
}

// spoolPart streams the part body into a randomly named temp file. The file
// body is never buffered as a whole in memory.
func (s *uploadSession) spoolPart(fieldName string, part *multipart.Part) (*Upload, error) {
	tmp, err := os.CreateTemp(s.dir, "graphql-upload-*")
	if err != nil {
		return nil, fmt.Errorf("creating temporary file for field %q: %w", fieldName, err)
	}
	tmpPath := tmp.Name()
	s.trackPath(tmpPath)

	size, copyErr := io.Copy(tmp, part)
	closeErr := tmp.Close()
	if copyErr != nil {
		_ = os.Remove(tmpPath)
		return nil, fmt.Errorf("spooling file field %q: %w", fieldName, copyErr)
	}
	if closeErr != nil {
		_ = os.Remove(tmpPath)
		return nil, fmt.Errorf("closing temporary file for field %q: %w", fieldName, closeErr)
	}

	return &Upload{
		Filename:    part.FileName(),
		ContentType: part.Header.Get("Content-Type"),
		Size:        size,
		path:        tmpPath,
		session:     s,
	}, nil
}

// validateUploadCorrespondence enforces the full map <-> files <-> variables
// contract before any GraphQL execution is allowed.
func validateUploadCorrespondence(variables map[string]interface{}, mapping map[string][]string, files map[string]*Upload) error {
	if variables == nil {
		return errors.New("operations.variables must be an object containing the mapped paths")
	}
	if len(mapping) == 0 {
		return errors.New("map must reference at least one file field")
	}

	declaredTargets := make(map[string]struct{})
	for fieldName, paths := range mapping {
		upload, ok := files[fieldName]
		if !ok || upload == nil {
			return fmt.Errorf("map references file field %q that was not received", fieldName)
		}
		if len(paths) == 0 {
			return fmt.Errorf("map entry for file field %q must contain at least one path", fieldName)
		}
		for _, rawPath := range paths {
			segments, err := parseUploadPath(rawPath)
			if err != nil {
				return err
			}
			if _, dup := declaredTargets[rawPath]; dup {
				return fmt.Errorf("target path %q is declared more than once", rawPath)
			}
			declaredTargets[rawPath] = struct{}{}
			if err := checkUploadPath(variables, segments, rawPath); err != nil {
				return err
			}
		}
	}

	for fieldName := range files {
		paths, ok := mapping[fieldName]
		if !ok || len(paths) == 0 {
			return fmt.Errorf("file field %q is present but has no non-empty map entry", fieldName)
		}
	}
	return nil
}

func applyUploadMapping(variables map[string]interface{}, mapping map[string][]string, files map[string]*Upload) error {
	for fieldName, paths := range mapping {
		upload := files[fieldName]
		for _, rawPath := range paths {
			segments, err := parseUploadPath(rawPath)
			if err != nil {
				return err
			}
			if err := assignUploadPath(variables, segments, upload); err != nil {
				return err
			}
		}
	}
	return nil
}

// parseUploadPath splits a dotted mapping path. Every path must start at the
// variables root. Segment-level index grammar is enforced while walking the
// actual JSON tree because a numeric-looking key is a legitimate object key.
func parseUploadPath(raw string) ([]string, error) {
	if raw == "" {
		return nil, errors.New("map path must not be empty")
	}
	segments := strings.Split(raw, ".")
	if segments[0] != "variables" {
		return nil, fmt.Errorf("map path %q must start with \"variables\"", raw)
	}
	for _, segment := range segments[1:] {
		if segment == "" {
			return nil, fmt.Errorf("map path %q contains an empty segment", raw)
		}
	}
	return segments, nil
}

// checkUploadPath walks segments against the decoded variables tree without
// creating anything. Object keys must already exist; array indices must be
// canonical (0 or no leading zero) and in bounds; the final slot must be JSON
// null.
func checkUploadPath(variables map[string]interface{}, segments []string, rawPath string) error {
	var node interface{} = variables
	for _, segment := range segments[1:] {
		switch current := node.(type) {
		case map[string]interface{}:
			value, ok := current[segment]
			if !ok {
				return fmt.Errorf("map path %q references missing object key %q", rawPath, segment)
			}
			node = value
		case []interface{}:
			index, err := parseArrayIndex(segment)
			if err != nil {
				return fmt.Errorf("map path %q: %w", rawPath, err)
			}
			if index < 0 || index >= len(current) {
				return fmt.Errorf("map path %q: array index %d is out of bounds (length %d)", rawPath, index, len(current))
			}
			node = current[index]
		default:
			return fmt.Errorf("map path %q cannot descend through %s at segment %q", rawPath, jsonTypeName(node), segment)
		}
	}
	if node != nil {
		return fmt.Errorf("map path %q target must be an existing JSON null", rawPath)
	}
	return nil
}

// assignUploadPath writes upload into the final slot of a validated path.
func assignUploadPath(variables map[string]interface{}, segments []string, upload *Upload) error {
	var parent interface{} = variables
	for _, segment := range segments[1 : len(segments)-1] {
		switch current := parent.(type) {
		case map[string]interface{}:
			parent = current[segment]
		case []interface{}:
			index, err := parseArrayIndex(segment)
			if err != nil {
				return err
			}
			parent = current[index]
		default:
			return errors.New("invalid upload path traversal")
		}
	}

	last := segments[len(segments)-1]
	switch target := parent.(type) {
	case map[string]interface{}:
		target[last] = upload
	case []interface{}:
		index, err := parseArrayIndex(last)
		if err != nil {
			return err
		}
		target[index] = upload
	default:
		return errors.New("invalid upload path target")
	}
	return nil
}

// parseArrayIndex accepts only "0" or a decimal integer without leading
// zeros. Negative numbers, signs, whitespace and overflow are rejected.
func parseArrayIndex(segment string) (int, error) {
	if segment == "0" {
		return 0, nil
	}
	if len(segment) == 0 || segment[0] == '0' {
		return 0, fmt.Errorf("invalid array index %q (leading zeros are not allowed)", segment)
	}
	for _, ch := range segment {
		if ch < '0' || ch > '9' {
			return 0, fmt.Errorf("invalid array index %q", segment)
		}
	}
	index, err := strconv.Atoi(segment)
	if err != nil {
		return 0, fmt.Errorf("invalid array index %q: %w", segment, err)
	}
	return index, nil
}

func jsonTypeName(value interface{}) string {
	if value == nil {
		return "null"
	}
	switch value.(type) {
	case map[string]interface{}:
		return "object"
	case []interface{}:
		return "array"
	case string:
		return "string"
	case bool:
		return "boolean"
	case float64, float32, int, int64:
		return "number"
	default:
		return fmt.Sprintf("%T", value)
	}
}
