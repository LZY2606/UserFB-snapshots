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
	"strconv"
	"strings"
	"sync"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/ast"
)

// ErrUploadClosed is returned by Upload.Open and by reads on readers that
// belonged to a request whose upload resources have already been released.
// It is safe to compare with errors.Is.
var ErrUploadClosed = errors.New("graphql handler: upload is closed")

// UploadConfig opts the Handler into the multipart/form-data GraphQL upload
// entry point. The zero value is not usable; TempDir must name an existing
// directory that the handler may create randomly named spool files in.
type UploadConfig struct {
	// TempDir is an existing directory used to spool uploaded file bodies.
	// The handler only creates and removes its own randomly named files
	// inside it and never modifies other entries.
	TempDir string
}

// Upload is the runtime value injected into GraphQL variables at the mapped
// null positions. A single uploaded file is represented by one *Upload value
// that may be referenced from several variable paths; every call to Open
// returns an independent cursor over the same spooled bytes.
type Upload struct {
	// Filename is the client-provided Content-Disposition file name. It is
	// metadata only and is never used to build a filesystem path.
	Filename string
	// ContentType is the raw Content-Type header of the file part, or ""
	// when the part did not carry one.
	ContentType string
	// Size is the number of actual file body bytes spooled to disk.
	Size int64

	session *uploadSession
	path    string
}

// Open returns a fresh ReadCloser positioned at the first byte of the
// original uploaded content. Each Open call has an independent cursor;
// closing one returned reader does not affect any other reader or the
// underlying spool file. The returned reader and Upload itself become
// unusable after the owning request finishes or its context is canceled.
func (u *Upload) Open() (io.ReadCloser, error) {
	if u == nil || u.session == nil {
		return nil, ErrUploadClosed
	}
	return u.session.open(u)
}

// UploadType is the GraphQL scalar used for upload variables and arguments.
// It accepts the *Upload values produced by the multipart entry point and
// passes them through the engine's normal variable validation and nested
// input/list coercion without any engine modification.
var UploadType = graphql.NewScalar(graphql.ScalarConfig{
	Name:        "Upload",
	Description: "The Upload scalar represents a file uploaded as part of a multipart/form-data GraphQL request.",
	Serialize: func(value interface{}) interface{} {
		switch v := value.(type) {
		case *Upload:
			return v
		case Upload:
			return &v
		default:
			return nil
		}
	},
	ParseValue: func(value interface{}) interface{} {
		switch v := value.(type) {
		case *Upload:
			return v
		case Upload:
			return &v
		default:
			// Values arriving through ordinary JSON variables are not
			// uploads; let the engine reject them as invalid scalar input.
			return nil
		}
	},
	ParseLiteral: func(valueAST ast.Value) interface{} {
		// Uploads can only be supplied through multipart variables, never
		// through a query literal.
		return nil
	},
})

// uploadFormError carries the HTTP status that the multipart entry point
// should answer with for a request-level (form contract) failure.
type uploadFormError struct {
	status int
	msg    string
}

func (e *uploadFormError) Error() string { return e.msg }

func badUploadf(format string, args ...interface{}) error {
	return &uploadFormError{status: http.StatusBadRequest, msg: fmt.Sprintf(format, args...)}
}

func serverUploadf(format string, args ...interface{}) error {
	return &uploadFormError{status: http.StatusInternalServerError, msg: fmt.Sprintf(format, args...)}
}

func isMultipartFormRequest(r *http.Request) bool {
	if r == nil {
		return false
	}
	mediaType, _, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	return err == nil && strings.EqualFold(mediaType, "multipart/form-data")
}

// uploadSession owns the per-request spool files and every reader handed
// out by Upload.Open. All state transitions are serialized by mu so that
// cancellation/cleanup races with Open and Read have a linearizable outcome:
// an operation that fully acquired the session before invalidation may
// complete, every later operation gets ErrUploadClosed.
type uploadSession struct {
	tempDir string

	mu      sync.Mutex
	closed  bool
	readers map[*uploadReader]struct{}
	paths   []string
}

func newUploadSession(tempDir string) *uploadSession {
	return &uploadSession{
		tempDir: tempDir,
		readers: make(map[*uploadReader]struct{}),
	}
}

// watchContext invalidates the session when ctx is canceled and closes the
// request body so a blocked multipart read can unblock. The returned stop
// function ends the watcher when the handler lifecycle completes normally.
func (s *uploadSession) watchContext(ctx context.Context, r *http.Request) func() {
	done := make(chan struct{})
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
	return func() { close(done) }
}

func (s *uploadSession) addPath(path string) {
	s.mu.Lock()
	s.paths = append(s.paths, path)
	s.mu.Unlock()
}

// open spools-independent reader for u. The session lock makes Open atomic
// with respect to invalidation.
func (s *uploadSession) open(u *Upload) (io.ReadCloser, error) {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, ErrUploadClosed
	}
	f, err := os.Open(u.path)
	if err != nil {
		s.mu.Unlock()
		return nil, err
	}
	rd := &uploadReader{session: s, file: f}
	s.readers[rd] = struct{}{}
	s.mu.Unlock()
	return rd, nil
}

// invalidate marks the session dead and closes every reader currently open.
// It does not remove spool files; close does that at handler teardown.
func (s *uploadSession) invalidate() {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return
	}
	s.closed = true
	readers := make([]*uploadReader, 0, len(s.readers))
	for rd := range s.readers {
		readers = append(readers, rd)
	}
	s.readers = nil
	s.mu.Unlock()

	for _, rd := range readers {
		_ = rd.Close()
	}
}

// close releases all readers and deletes every spool file created by this
// request. It is idempotent and safe to run during panic unwinding.
func (s *uploadSession) close() {
	s.invalidate()

	s.mu.Lock()
	paths := s.paths
	s.paths = nil
	s.mu.Unlock()

	for _, path := range paths {
		_ = os.Remove(path)
	}
}

func (s *uploadSession) isClosed() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.closed
}

func (s *uploadSession) forgetReader(rd *uploadReader) {
	s.mu.Lock()
	delete(s.readers, rd)
	s.mu.Unlock()
}

// uploadReader is an independent cursor over one spool file.
type uploadReader struct {
	session   *uploadSession
	file      *os.File
	closeOnce sync.Once
}

func (r *uploadReader) Read(p []byte) (int, error) {
	// Check session state before touching the file so a read that starts
	// after invalidation always reports ErrUploadClosed.
	if r.session.isClosed() {
		return 0, ErrUploadClosed
	}
	n, err := r.file.Read(p)
	if err != nil && r.session.isClosed() {
		// Invalidation closed the underlying descriptor concurrently.
		return n, ErrUploadClosed
	}
	return n, err
}

func (r *uploadReader) Close() error {
	r.closeOnce.Do(func() {
		r.session.forgetReader(r)
		_ = r.file.Close()
	})
	return nil
}

// handleMultipartUpload is the production entry point for enabled upload
// requests. All resource preparation and teardown lives in this Handler
// lifecycle; NewRequestOptions is intentionally not involved.
func (h *Handler) handleMultipartUpload(ctx context.Context, w http.ResponseWriter, r *http.Request) {
	session := newUploadSession(h.uploadConfig.TempDir)
	stopWatch := session.watchContext(ctx, r)
	defer stopWatch()
	// Runs on normal return, on resolver/GraphQL/response failures and while
	// a panic unwinds through the handler. Panics are not recovered here.
	defer session.close()

	opts, err := parseMultipartUpload(r, session)
	if err != nil {
		writeUploadError(w, err)
		return
	}

	h.executeRequest(ctx, w, r, opts)
}

func writeUploadError(w http.ResponseWriter, err error) {
	status := http.StatusBadRequest
	var formErr *uploadFormError
	if errors.As(err, &formErr) {
		status = formErr.status
	}
	http.Error(w, err.Error(), status)
}

// parseMultipartUpload consumes the whole multipart body, streams file parts
// to randomly named spool files, validates the operations/map contract and
// injects the *Upload values into the operations variables tree. It returns
// no GraphQL options until the complete MIME tail and every association
// check has succeeded, so no resolver can run against a partial mapping.
func parseMultipartUpload(r *http.Request, session *uploadSession) (*RequestOptions, error) {
	mediaType, params, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if err != nil || !strings.EqualFold(mediaType, "multipart/form-data") {
		return nil, badUploadf("expected multipart/form-data content type")
	}
	boundary := params["boundary"]
	if boundary == "" {
		return nil, badUploadf("multipart request is missing the boundary parameter")
	}
	if r.Body == nil {
		return nil, badUploadf("multipart request has an empty body")
	}

	info, err := os.Stat(session.tempDir)
	if err != nil || !info.IsDir() {
		return nil, serverUploadf("upload temporary directory %q is not available", session.tempDir)
	}

	reader := multipart.NewReader(r.Body, boundary)

	var operationsRaw, mapRaw []byte
	operationsCount, mapCount := 0, 0
	files := make(map[string]*Upload)

	for {
		part, err := reader.NextPart()
		if err != nil {
			// A complete multipart body ends with the exact io.EOF
			// sentinel. A wrapped EOF here means the framing tail was
			// truncated or garbled.
			if err == io.EOF {
				break
			}
			if errors.Is(err, io.EOF) {
				return nil, badUploadf("truncated multipart body: incomplete MIME closing boundary")
			}
			return nil, badUploadf("malformed multipart body: %v", err)
		}

		fieldName := part.FormName()
		fileName := part.FileName()

		if fileName != "" {
			if _, duplicate := files[fieldName]; duplicate {
				_ = part.Close()
				return nil, badUploadf("duplicate file field %q", fieldName)
			}
			upload, stageErr := session.stageFile(part, fieldName, fileName)
			_ = part.Close()
			if stageErr != nil {
				return nil, stageErr
			}
			files[fieldName] = upload
			continue
		}

		data, readErr := io.ReadAll(part)
		_ = part.Close()
		if readErr != nil {
			return nil, badUploadf("reading multipart field %q: %v", fieldName, readErr)
		}

		switch fieldName {
		case "operations":
			operationsCount++
			if operationsCount > 1 {
				return nil, badUploadf("operations field must appear exactly once")
			}
			operationsRaw = data
		case "map":
			mapCount++
			if mapCount > 1 {
				return nil, badUploadf("map field must appear exactly once")
			}
			mapRaw = data
		default:
			return nil, badUploadf("unexpected multipart field %q", fieldName)
		}
	}

	if operationsCount == 0 {
		return nil, badUploadf("missing required operations field")
	}
	if mapCount == 0 {
		return nil, badUploadf("missing required map field")
	}

	// operations is a single JSON object; keep the generic tree so the
	// mapped null slots can be replaced in place.
	var operations map[string]interface{}
	if err := json.Unmarshal(operationsRaw, &operations); err != nil || operations == nil {
		return nil, badUploadf("operations must be a single JSON object: %v", err)
	}
	if queryValue, present := operations["query"]; present && queryValue != nil {
		if _, ok := queryValue.(string); !ok {
			return nil, badUploadf("operations.query must be a string")
		}
	}
	if operationNameValue, present := operations["operationName"]; present && operationNameValue != nil {
		if _, ok := operationNameValue.(string); !ok {
			return nil, badUploadf("operations.operationName must be a string")
		}
	}
	if variablesValue, present := operations["variables"]; present && variablesValue != nil {
		if _, ok := variablesValue.(map[string]interface{}); !ok {
			return nil, badUploadf("operations.variables must be a JSON object")
		}
	}

	var mapping map[string]interface{}
	if err := json.Unmarshal(mapRaw, &mapping); err != nil || mapping == nil {
		return nil, badUploadf("map must be a JSON object: %v", err)
	}

	type assignment struct {
		field string
		slot  func(interface{})
	}
	assignments := make([]assignment, 0)
	declaredTargets := make(map[string]struct{})

	// Resolve and validate every path before mutating the variables tree.
	for fieldName, pathListValue := range mapping {
		pathList, ok := pathListValue.([]interface{})
		if !ok {
			return nil, badUploadf("map[%q] must be a JSON array of variable paths", fieldName)
		}
		if len(pathList) == 0 {
			return nil, badUploadf("map[%q] references no variable paths", fieldName)
		}
		if _, hasFile := files[fieldName]; !hasFile {
			return nil, badUploadf("map references file field %q but no such file part was received", fieldName)
		}

		for _, pathValue := range pathList {
			path, ok := pathValue.(string)
			if !ok {
				return nil, badUploadf("map[%q] contains a non-string path", fieldName)
			}
			slot, resolveErr := resolveVariableSlot(operations, path)
			if resolveErr != nil {
				return nil, badUploadf("invalid path %q in map[%q]: %v", path, fieldName, resolveErr)
			}
			if _, repeated := declaredTargets[path]; repeated {
				return nil, badUploadf("target path %q is declared more than once", path)
			}
			declaredTargets[path] = struct{}{}
			assignments = append(assignments, assignment{field: fieldName, slot: slot})
		}
	}

	// Every received file must have exactly one map key with a non-empty
	// reference list (map keys are unique JSON object keys).
	for fieldName := range files {
		pathListValue, referenced := mapping[fieldName]
		if !referenced {
			return nil, badUploadf("file field %q is not referenced by map", fieldName)
		}
		pathList, ok := pathListValue.([]interface{})
		if !ok || len(pathList) == 0 {
			return nil, badUploadf("map[%q] must contain a non-empty path list", fieldName)
		}
	}

	// Whole correspondence checked: now perform the injections. All slots
	// for one file receive the same *Upload, so both references share one
	// spool file while Open gives independent cursors.
	for _, assignment := range assignments {
		assignment.slot(files[assignment.field])
	}

	opts := &RequestOptions{}
	if query, ok := operations["query"].(string); ok {
		opts.Query = query
	}
	if operationName, ok := operations["operationName"].(string); ok {
		opts.OperationName = operationName
	}
	if variables, ok := operations["variables"].(map[string]interface{}); ok {
		opts.Variables = variables
	}
	return opts, nil
}

// stageFile streams one file part body into a randomly named temp file in
// TempDir. The client filename is recorded as metadata only.
func (s *uploadSession) stageFile(part *multipart.Part, fieldName, clientFilename string) (*Upload, error) {
	tmp, err := os.CreateTemp(s.tempDir, "graphql-upload-*")
	if err != nil {
		return nil, serverUploadf("cannot create spool file in %q: %v", s.tempDir, err)
	}
	path := tmp.Name()
	s.addPath(path)

	size, copyErr := io.Copy(tmp, part)
	if copyErr != nil {
		_ = tmp.Close()
		return nil, badUploadf("streaming file field %q to temporary storage: %v", fieldName, copyErr)
	}
	if err := tmp.Close(); err != nil {
		return nil, serverUploadf("closing spool file for field %q: %v", fieldName, err)
	}

	return &Upload{
		Filename:    clientFilename,
		ContentType: part.Header.Get("Content-Type"),
		Size:        size,
		session:     s,
		path:        path,
	}, nil
}

// resolveVariableSlot walks a dotted path starting at the operations object
// (whose first segment must be "variables") and returns a setter for the
// final slot. Existing object keys must be present; array indices must be
// "0" or a decimal integer without leading zeros and in bounds; the final
// slot must currently hold JSON null. No intermediate objects or array
// holes are created.
func resolveVariableSlot(root map[string]interface{}, path string) (func(interface{}), error) {
	segments := strings.Split(path, ".")
	if len(segments) < 2 || segments[0] != "variables" {
		return nil, errors.New(`path must start with "variables"`)
	}

	var current interface{} = root
	for i, segment := range segments {
		lastSegment := i == len(segments)-1

		switch container := current.(type) {
		case map[string]interface{}:
			value, exists := container[segment]
			if !exists {
				return nil, fmt.Errorf("object key %q does not exist", segment)
			}
			if lastSegment {
				if value != nil {
					return nil, errors.New("final position is not JSON null")
				}
				target := container
				key := segment
				return func(v interface{}) { target[key] = v }, nil
			}
			current = value

		case []interface{}:
			index, validIndex := parseArrayIndex(segment)
			if !validIndex {
				return nil, fmt.Errorf("array index %q is not 0 or a decimal integer without leading zeros", segment)
			}
			if index >= len(container) {
				return nil, fmt.Errorf("array index %d is out of bounds (length %d)", index, len(container))
			}
			if lastSegment {
				if container[index] != nil {
					return nil, errors.New("final position is not JSON null")
				}
				target := container
				slotIndex := index
				return func(v interface{}) { target[slotIndex] = v }, nil
			}
			current = container[index]

		default:
			return nil, fmt.Errorf("segment %q traverses a value that is neither an object nor an array", segment)
		}
	}

	return nil, errors.New("path does not identify a variable position")
}

// parseArrayIndex accepts "0" or a non-zero-leading decimal integer that
// fits an int.
func parseArrayIndex(segment string) (int, bool) {
	if segment == "0" {
		return 0, true
	}
	if len(segment) == 0 || segment[0] < '1' || segment[0] > '9' {
		return 0, false
	}
	for i := 0; i < len(segment); i++ {
		if segment[i] < '0' || segment[i] > '9' {
			return 0, false
		}
	}
	index, err := strconv.Atoi(segment)
	if err != nil {
		return 0, false
	}
	return index, true
}
