package handler

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"net/http"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/ast"
)

// ErrUploadClosed is returned by Upload.Open and by reads on an Upload
// reader once the owning request has been cleaned up or its context has
// been canceled. It is safe to match with errors.Is.
var ErrUploadClosed = errors.New("handler: upload is closed")

// UploadConfig explicitly enables the multipart/form-data upload entry
// point on a Handler. When Config.Uploads is nil the handler keeps its
// historical JSON, url-encoded and GET behavior exactly.
type UploadConfig struct {
	// TempDir is an existing directory in which uploaded file bodies are
	// spooled to randomly named temporary files. Files created for a
	// request are removed again when the request finishes (including on
	// failure or panic). The handler never creates paths from client
	// supplied filenames.
	TempDir string
}

// UploadType is the GraphQL scalar used to expose multipart file parts to
// resolvers as *Upload values. It travels through the graphql-go variable
// validation and nested input/list coercion unchanged; the bundled
// graphql engine is not modified.
var UploadType = graphql.NewScalar(graphql.ScalarConfig{
	Name:        "Upload",
	Description: "The Upload scalar represents a file received as a part of a multipart/form-data request.",
	Serialize: func(value interface{}) interface{} {
		// Upload values are input-only; resolvers return their own data.
		return nil
	},
	ParseValue: func(value interface{}) interface{} {
		switch upload := value.(type) {
		case *Upload:
			return upload
		case Upload:
			return &upload
		default:
			return nil
		}
	},
	ParseLiteral: func(_ ast.Value) interface{} {
		// Uploads can only arrive through the multipart variable mapping,
		// never as a GraphQL literal.
		return nil
	},
})

// Upload is one spooled multipart file. The same *Upload value is placed
// at every variable path declared for its form field, so a single file can
// feed several arguments without copying its bytes per reference.
type Upload struct {
	// Filename is the client supplied multipart filename, used as metadata
	// only. It is never used to build a filesystem path.
	Filename string

	// ContentType is the original Content-Type header of the file part,
	// verbatim. It is empty when the part did not declare one.
	ContentType string

	// Size is the number of actual file bytes spooled.
	Size int64

	session *uploadSession
	path    string
}

// Open returns an independent cursor over the original file bytes, always
// starting at offset zero. Every call opens a fresh file handle; closing
// the returned ReadCloser does not affect readers opened for other
// references or other Open calls.
func (u *Upload) Open() (io.ReadCloser, error) {
	if u == nil || u.session == nil {
		return nil, ErrUploadClosed
	}
	return u.session.openReader(u.path)
}

// uploadRequestError is a request-level failure that must be reported with
// an HTTP status (always 400 for malformed upload requests, 500 for
// server-side spool problems).
type uploadRequestError struct {
	status  int
	message string
}

func (e *uploadRequestError) Error() string { return e.message }

// spooledFile describes one file part after its body has been streamed to
// a temporary file.
type spooledFile struct {
	field       string
	filename    string
	contentType string
	size        int64
	path        string
	upload      *Upload
}

// uploadSession owns the per-request temporary files and every reader
// opened through Upload.Open. All state is guarded by mu so cancellation,
// Open/Read and request teardown can race safely.
type uploadSession struct {
	ctx  context.Context
	body io.Closer
	done chan struct{}
	once sync.Once

	mu      sync.Mutex
	closed  bool
	files   []string
	readers map[*uploadReader]struct{}
}

func newUploadSession(ctx context.Context, body io.Closer) *uploadSession {
	s := &uploadSession{
		ctx:     ctx,
		body:    body,
		done:    make(chan struct{}),
		readers: make(map[*uploadReader]struct{}),
	}
	go s.watchContext()
	return s
}

// watchContext invalidates the session when the request context is
// canceled. Closing the request body unblocks a multipart read that is
// stuck on a slow or truncated client.
func (s *uploadSession) watchContext() {
	if s.ctx == nil {
		return
	}
	select {
	case <-s.ctx.Done():
		s.invalidate()
		if s.body != nil {
			_ = s.body.Close()
		}
	case <-s.done:
	}
}

func (s *uploadSession) addFile(path string) {
	s.mu.Lock()
	s.files = append(s.files, path)
	s.mu.Unlock()
}

// invalidate marks the session dead and closes all currently open readers.
// It is idempotent and safe to call concurrently with Open and Read.
func (s *uploadSession) invalidate() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.closed = true
	readers := make([]*uploadReader, 0, len(s.readers))
	for reader := range s.readers {
		readers = append(readers, reader)
	}
	s.readers = nil
	s.mu.Unlock()

	for _, reader := range readers {
		reader.closeFile()
	}
}

// close runs full request teardown: stop the cancellation watcher, revoke
// all handles/readers and delete the temporary files this request created.
func (s *uploadSession) close() {
	s.once.Do(func() { close(s.done) })
	s.invalidate()

	s.mu.Lock()
	files := s.files
	s.files = nil
	s.mu.Unlock()

	for _, path := range files {
		_ = os.Remove(path)
	}
}

func (s *uploadSession) active() error {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.checkLocked()
}

// checkLocked reports whether a new operation may start. The caller must
// hold s.mu.
func (s *uploadSession) checkLocked() error {
	if s.closed {
		return ErrUploadClosed
	}
	if s.ctx != nil && s.ctx.Err() != nil {
		return ErrUploadClosed
	}
	return nil
}

func (s *uploadSession) isClosed() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.closed
}

func (s *uploadSession) openReader(path string) (io.ReadCloser, error) {
	s.mu.Lock()
	if err := s.checkLocked(); err != nil {
		s.mu.Unlock()
		return nil, err
	}
	file, err := os.Open(path)
	if err != nil {
		s.mu.Unlock()
		return nil, err
	}
	reader := &uploadReader{session: s, file: file}
	s.readers[reader] = struct{}{}
	s.mu.Unlock()
	return reader, nil
}

func (s *uploadSession) unregister(reader *uploadReader) {
	s.mu.Lock()
	defer s.mu.Unlock()
	delete(s.readers, reader)
}

// uploadReader is an independent cursor over one spooled file.
type uploadReader struct {
	session   *uploadSession
	file      *os.File
	closeOnce sync.Once
}

func (r *uploadReader) Read(p []byte) (int, error) {
	if err := r.session.active(); err != nil {
		return 0, err
	}
	n, err := r.file.Read(p)
	// Teardown or cancellation may have closed the underlying file while
	// this read was in flight; report the contract error.
	if err != nil && r.session.isClosed() {
		return n, ErrUploadClosed
	}
	return n, err
}

// Close is idempotent: closing an already closed reader is safe and never
// returns an error.
func (r *uploadReader) Close() error {
	r.closeOnce.Do(func() {
		_ = r.file.Close()
		r.session.unregister(r)
	})
	return nil
}

// closeFile closes the underlying file without touching the session set;
// used by session invalidation.
func (r *uploadReader) closeFile() {
	r.closeOnce.Do(func() { _ = r.file.Close() })
}

// prepareRequest chooses the parsing strategy for a request. Multipart
// uploads are handled by the upload path only when Uploads is configured
// and the media type is multipart/form-data; every other request (including
// multipart when the feature is disabled) uses the unchanged
// NewRequestOptions path.
func (h *Handler) prepareRequest(ctx context.Context, r *http.Request) (*RequestOptions, *uploadSession, *uploadRequestError) {
	if h.uploads == nil {
		return NewRequestOptions(r), nil, nil
	}

	mediaType, params, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if err != nil || mediaType != "multipart/form-data" {
		return NewRequestOptions(r), nil, nil
	}

	return h.parseUploadRequest(ctx, r, params)
}

func writeUploadRequestError(w http.ResponseWriter, requestErr *uploadRequestError) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(requestErr.status)
	_ = json.NewEncoder(w).Encode(map[string]interface{}{
		"errors": []map[string]interface{}{
			{"message": requestErr.message},
		},
	})
}

// parseUploadRequest implements the graphql-multipart request contract used
// by this handler:
//
//   - operations: exactly one JSON object with query/operationName/variables
//   - map: exactly one JSON object mapping a file field name to variable
//     paths
//   - file parts: streamed to random temp files as they arrive, in any order
//
// All correspondence and path checks complete before the returned options
// are handed to graphql.Do.
func (h *Handler) parseUploadRequest(ctx context.Context, r *http.Request, mediaParams map[string]string) (*RequestOptions, *uploadSession, *uploadRequestError) {
	boundary := mediaParams["boundary"]
	if boundary == "" {
		return nil, nil, &uploadRequestError{
			status:  http.StatusBadRequest,
			message: "multipart/form-data request is missing the multipart boundary",
		}
	}

	tempDir := h.uploads.TempDir
	if info, err := os.Stat(tempDir); err != nil || !info.IsDir() {
		return nil, nil, &uploadRequestError{
			status:  http.StatusInternalServerError,
			message: "upload Config.Uploads.TempDir must name an existing directory",
		}
	}
	if r.Body == nil {
		return nil, nil, &uploadRequestError{
			status:  http.StatusBadRequest,
			message: "multipart/form-data request has no body",
		}
	}

	session := newUploadSession(ctx, r.Body)
	reader := multipart.NewReader(r.Body, boundary)

	var operationsRaw, mapRaw []byte
	operationsCount, mapCount := 0, 0
	files := make([]*spooledFile, 0)
	fileFields := make(map[string]struct{})

	fail := func(status int, format string, args ...interface{}) (*RequestOptions, *uploadSession, *uploadRequestError) {
		session.close()
		return nil, nil, &uploadRequestError{status: status, message: fmt.Sprintf(format, args...)}
	}

	for {
		part, err := reader.NextPart()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			return fail(http.StatusBadRequest, "malformed multipart body: %v", err)
		}

		field := part.FormName()
		filename := part.FileName()

		switch {
		case field == "operations" && filename == "":
			operationsCount++
			if operationsCount > 1 {
				_ = part.Close()
				return fail(http.StatusBadRequest, "operations field must appear exactly once")
			}
			data, readErr := io.ReadAll(part)
			_ = part.Close()
			if readErr != nil {
				return fail(http.StatusBadRequest, "cannot read operations field: %v", readErr)
			}
			operationsRaw = data

		case field == "map" && filename == "":
			mapCount++
			if mapCount > 1 {
				_ = part.Close()
				return fail(http.StatusBadRequest, "map field must appear exactly once")
			}
			data, readErr := io.ReadAll(part)
			_ = part.Close()
			if readErr != nil {
				return fail(http.StatusBadRequest, "cannot read map field: %v", readErr)
			}
			mapRaw = data

		case filename != "":
			if _, duplicated := fileFields[field]; duplicated {
				_ = part.Close()
				return fail(http.StatusBadRequest, "duplicate file field %q", field)
			}
			fileFields[field] = struct{}{}

			tmp, createErr := os.CreateTemp(tempDir, "graphql-upload-*")
			if createErr != nil {
				_ = part.Close()
				return fail(http.StatusInternalServerError, "cannot create temporary upload file: %v", createErr)
			}
			tmpPath := tmp.Name()
			session.addFile(tmpPath)

			n, copyErr := io.Copy(tmp, part)
			closeErr := tmp.Close()
			_ = part.Close()
			if copyErr != nil {
				return fail(http.StatusBadRequest, "truncated or unreadable file part %q: %v", field, copyErr)
			}
			if closeErr != nil {
				return fail(http.StatusInternalServerError, "cannot finalize temporary upload file: %v", closeErr)
			}

			files = append(files, &spooledFile{
				field:       field,
				filename:    filename,
				contentType: part.Header.Get("Content-Type"),
				size:        n,
				path:        tmpPath,
			})

		default:
			// Additional ordinary form fields are outside the upload
			// contract; drain them so the multipart stream stays aligned.
			_, _ = io.Copy(io.Discard, part)
			_ = part.Close()
		}
	}

	if operationsCount != 1 {
		return fail(http.StatusBadRequest, "operations field is required and must appear exactly once")
	}
	if mapCount != 1 {
		return fail(http.StatusBadRequest, "map field is required and must appear exactly once")
	}

	// operations must be one JSON object.
	var operations map[string]interface{}
	if err := json.Unmarshal(operationsRaw, &operations); err != nil || operations == nil {
		return fail(http.StatusBadRequest, "operations must be a single JSON object: %v", err)
	}
	query, _ := operations["query"].(string)
	operationName, _ := operations["operationName"].(string)
	if raw, present := operations["query"]; present && raw != nil {
		if _, ok := raw.(string); !ok {
			return fail(http.StatusBadRequest, "operations.query must be a string")
		}
	}
	if raw, present := operations["operationName"]; present && raw != nil {
		if _, ok := raw.(string); !ok {
			return fail(http.StatusBadRequest, "operations.operationName must be a string")
		}
	}

	variables := make(map[string]interface{})
	if raw, present := operations["variables"]; present && raw != nil {
		variablesMap, ok := raw.(map[string]interface{})
		if !ok {
			return fail(http.StatusBadRequest, "operations.variables must be a JSON object")
		}
		variables = variablesMap
	}

	// map must be a JSON object of field name -> string path array.
	var pathMap map[string][]string
	if err := json.Unmarshal(mapRaw, &pathMap); err != nil || pathMap == nil {
		return fail(http.StatusBadRequest, "map must be a JSON object mapping file fields to path arrays: %v", err)
	}

	fileByField := make(map[string]*spooledFile, len(files))
	for _, file := range files {
		fileByField[file.field] = file
	}

	type binding struct {
		file *spooledFile
		set  func(*Upload)
		path string
	}
	bindings := make([]binding, 0)
	claimedTargets := make(map[string]struct{})

	mapFields := make([]string, 0, len(pathMap))
	for field := range pathMap {
		mapFields = append(mapFields, field)
	}
	sort.Strings(mapFields)

	for _, field := range mapFields {
		paths := pathMap[field]
		if len(paths) == 0 {
			return fail(http.StatusBadRequest, "map entry for file field %q must be a non-empty path list", field)
		}
		file, exists := fileByField[field]
		if !exists {
			return fail(http.StatusBadRequest, "map references file field %q but no file part was received", field)
		}

		for _, path := range paths {
			if _, duplicated := claimedTargets[path]; duplicated {
				return fail(http.StatusBadRequest, "target path %q is declared more than once", path)
			}
			claimedTargets[path] = struct{}{}

			setter, err := bindUploadPath(variables, path)
			if err != nil {
				return fail(http.StatusBadRequest, "%v", err)
			}
			bindings = append(bindings, binding{file: file, set: setter, path: path})
		}
	}

	// Every received file must have exactly one non-empty map entry.
	for _, file := range files {
		paths, referenced := pathMap[file.field]
		if !referenced || len(paths) == 0 {
			return fail(http.StatusBadRequest, "file field %q is not referenced by a non-empty map entry", file.field)
		}
	}

	// The complete correspondence check succeeded. Materialize one Upload
	// per file and inject the same pointer at every declared target; only
	// now may GraphQL read the variables.
	for _, file := range files {
		file.upload = &Upload{
			Filename:    file.filename,
			ContentType: file.contentType,
			Size:        file.size,
			session:     session,
			path:        file.path,
		}
	}
	for _, binding := range bindings {
		binding.set(binding.file.upload)
	}

	return &RequestOptions{
		Query:         query,
		Variables:     variables,
		OperationName: operationName,
	}, session, nil
}

// bindUploadPath validates a dot-separated path rooted at "variables" and
// returns a setter that writes an *Upload into the final position. Object
// keys must already exist, array indices must be canonical decimal integers
// within bounds, and the final value must currently be JSON null. No
// intermediate objects or array holes are created.
func bindUploadPath(variables map[string]interface{}, path string) (func(*Upload), error) {
	segments := strings.Split(path, ".")
	if len(segments) < 2 || segments[0] != "variables" {
		return nil, fmt.Errorf("invalid map path %q: paths must start with \"variables.\"", path)
	}

	current := interface{}(variables)
	rest := segments[1:]
	for i, segment := range rest {
		last := i == len(rest)-1

		switch container := current.(type) {
		case map[string]interface{}:
			value, exists := container[segment]
			if !exists {
				return nil, fmt.Errorf("invalid map path %q: object key %q does not exist", path, segment)
			}
			if last {
				if value != nil {
					return nil, fmt.Errorf("invalid map path %q: final position must originally be JSON null", path)
				}
				parent := container
				key := segment
				return func(upload *Upload) { parent[key] = upload }, nil
			}
			current = value

		case []interface{}:
			if !isCanonicalArrayIndex(segment) {
				return nil, fmt.Errorf("invalid map path %q: %q is not a valid array index", path, segment)
			}
			index, _ := strconv.Atoi(segment)
			if index >= len(container) {
				return nil, fmt.Errorf("invalid map path %q: array index %d is out of range (length %d)", path, index, len(container))
			}
			value := container[index]
			if last {
				if value != nil {
					return nil, fmt.Errorf("invalid map path %q: final position must originally be JSON null", path)
				}
				array := container
				idx := index
				return func(upload *Upload) { array[idx] = upload }, nil
			}
			current = value

		default:
			return nil, fmt.Errorf("invalid map path %q: segment %q traverses a value that is neither an object nor an array", path, segment)
		}
	}

	return nil, fmt.Errorf("invalid map path %q", path)
}

// isCanonicalArrayIndex accepts "0" and decimal integers without leading
// zeroes.
func isCanonicalArrayIndex(segment string) bool {
	if segment == "0" {
		return true
	}
	if len(segment) == 0 || segment[0] == '0' {
		return false
	}
	for i := 0; i < len(segment); i++ {
		if segment[i] < '0' || segment[i] > '9' {
			return false
		}
	}
	return true
}
