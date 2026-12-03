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
	"regexp"
	"sort"
	"strconv"
	"strings"
	"sync"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/ast"
)

// ErrUploadClosed is returned by Upload.Open and by reads on upload readers
// after the request-scoped upload resources have been invalidated or released
// (request finished, context canceled or the session was torn down).
//
// Callers should use errors.Is to detect it.
var ErrUploadClosed = errors.New("graphql-handler: upload is no longer available")

// UploadType is the GraphQL scalar used to represent a streamed file upload.
// Register it in the schema (for example as an argument type of a mutation)
// and the handler injects *Upload values wherever the multipart "map" assigns
// a file. The engine's normal variable validation and input/list coercion run
// against this scalar; the engine is not modified.
var UploadType = graphql.NewScalar(graphql.ScalarConfig{
	Name:        "Upload",
	Description: "A file upload streamed to a request-scoped temporary file.",
	Serialize: func(value interface{}) interface{} {
		// Uploads are inputs; resolvers normally return derived data instead.
		// Serializing the metadata keeps a resolver that returns the Upload
		// itself from emitting internal state.
		if u, ok := value.(*Upload); ok {
			return map[string]interface{}{
				"filename":    u.Filename,
				"contentType": u.ContentType,
				"size":        u.Size,
			}
		}
		return nil
	},
	ParseValue: func(value interface{}) interface{} {
		if u, ok := value.(*Upload); ok {
			return u
		}
		// Values arriving as raw JSON (or anything else) are not uploads;
		// returning nil makes the engine reject them through its normal
		// scalar validation path.
		return nil
	},
	ParseLiteral: func(_ ast.Value) interface{} {
		// Uploads can only be supplied through variables, never as query
		// literals.
		return nil
	},
})

// UploadConfig explicitly enables multipart/form-data upload handling.
type UploadConfig struct {
	// TempDir is an existing directory in which request upload bodies are
	// staged as randomly named temporary files. The handler only creates and
	// removes its own files inside this directory and never touches other
	// entries.
	TempDir string
}

// Upload is the runtime value delivered to resolvers (and nested input/list
// positions) for one uploaded file segment. A single Upload may be assigned to
// several variable paths; every Open returns an independent cursor over the
// same staged bytes without copying the file per reference.
type Upload struct {
	// Filename is the client-supplied multipart filename. It is metadata only
	// and is never used to build a filesystem path.
	Filename string

	// ContentType is the Content-Type header of the file part, preserved
	// verbatim. It is the empty string when the part carried no header.
	ContentType string

	// Size is the number of actual file bytes streamed to the temporary file.
	Size int64

	session *uploadSession
	tmpPath string
}

// Open opens the uploaded bytes from the beginning. Each call returns a fresh
// reader with its own cursor; closing one reader does not affect readers
// returned by other Open calls (including other references to the same file).
//
// After the request session is invalidated (context cancellation) or released
// (handler return), Open returns an error wrapping ErrUploadClosed.
func (u *Upload) Open() (io.ReadCloser, error) {
	if u == nil || u.session == nil {
		return nil, ErrUploadClosed
	}
	return u.session.open(u)
}

// uploadSession owns the resources created for one multipart request: the
// staged temporary files and every reader handed out by Upload.Open. All
// state is guarded by mu so cancellation, Open/Read and cleanup can interleave
// safely.
type uploadSession struct {
	tempDir string

	mu      sync.Mutex
	dead    bool
	readers map[*uploadReader]struct{}
	files   []string
}

func newUploadSession(tempDir string) *uploadSession {
	if tempDir == "" {
		tempDir = os.TempDir()
	}
	return &uploadSession{
		tempDir: tempDir,
		readers: make(map[*uploadReader]struct{}),
	}
}

// errUploadStorage marks failures that happen while creating/writing a
// temporary file (server-side storage problems) as opposed to malformed
// client multipart content.
var errUploadStorage = errors.New("upload storage failure")

// stage streams one file part to a randomly named temporary file. The file
// body is never buffered as a whole in memory.
func (s *uploadSession) stage(filename, contentType string, src io.Reader) (*Upload, error) {
	f, err := os.CreateTemp(s.tempDir, "graphql-upload-*")
	if err != nil {
		return nil, fmt.Errorf("%w: create temp file in %q: %v", errUploadStorage, s.tempDir, err)
	}
	tmpPath := f.Name()

	n, copyErr := io.Copy(f, src)
	closeErr := f.Close()
	if copyErr != nil {
		_ = os.Remove(tmpPath)
		return nil, fmt.Errorf("stream upload body: %w", copyErr)
	}
	if closeErr != nil {
		_ = os.Remove(tmpPath)
		return nil, fmt.Errorf("close temp file: %w", closeErr)
	}

	u := &Upload{
		Filename:    filename,
		ContentType: contentType,
		Size:        n,
		session:     s,
		tmpPath:     tmpPath,
	}

	s.mu.Lock()
	s.files = append(s.files, tmpPath)
	s.mu.Unlock()
	return u, nil
}

func (s *uploadSession) open(u *Upload) (io.ReadCloser, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.dead {
		return nil, ErrUploadClosed
	}
	f, err := os.Open(u.tmpPath)
	if err != nil {
		if s.dead {
			return nil, ErrUploadClosed
		}
		return nil, fmt.Errorf("open staged upload: %w", err)
	}
	r := &uploadReader{u: u, f: f}
	s.readers[r] = struct{}{}
	return r, nil
}

func (s *uploadSession) alive() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return !s.dead
}

func (s *uploadSession) unregister(r *uploadReader) {
	s.mu.Lock()
	delete(s.readers, r)
	s.mu.Unlock()
}

// invalidate marks the session dead and force-closes every reader that is
// still open. It is safe to call multiple times and concurrently with Open.
// A reader whose Open completed before invalidation is closed here; a reader
// whose Open runs after sees ErrUploadClosed.
func (s *uploadSession) invalidate() {
	s.mu.Lock()
	if s.dead {
		s.mu.Unlock()
		return
	}
	s.dead = true
	readers := make([]*uploadReader, 0, len(s.readers))
	for r := range s.readers {
		readers = append(readers, r)
	}
	s.mu.Unlock()

	for _, r := range readers {
		r.forceClose()
	}
}

// cleanup invalidates the session, closes all remaining readers and deletes
// every temporary file created by this request. It never removes anything
// else from TempDir.
func (s *uploadSession) cleanup() {
	s.invalidate()

	s.mu.Lock()
	paths := append([]string(nil), s.files...)
	s.mu.Unlock()

	for _, p := range paths {
		_ = os.Remove(p)
	}
}

// uploadReader is an independent cursor over one staged file.
type uploadReader struct {
	u *Upload
	f *os.File

	mu     sync.Mutex
	closed bool
}

func (r *uploadReader) Read(p []byte) (int, error) {
	// Fast invalidation check so a Read that races cancellation never
	// returns a usable handle after the session is gone.
	if !r.u.session.alive() {
		return 0, ErrUploadClosed
	}
	n, err := r.f.Read(p)
	if err != nil && !r.u.session.alive() {
		// The underlying file may have been closed by invalidation while the
		// read was in flight; normalize to the contract error.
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
	err := r.f.Close()
	r.u.session.unregister(r)
	return err
}

// forceClose is used by session invalidation. It is idempotent and does not
// unregister the reader (the session is tearing down anyway).
func (r *uploadReader) forceClose() {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.closed {
		return
	}
	r.closed = true
	_ = r.f.Close()
}

// isMultipartFormRequest reports whether the request carries a
// multipart/form-data media type (boundary parameters are left to the
// multipart reader, which reports malformed envelopes as protocol errors).
func isMultipartFormRequest(r *http.Request) bool {
	mediaType, _, err := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if err != nil {
		return false
	}
	return mediaType == "multipart/form-data"
}

// handleUploadRequest implements the multipart upload production path for both
// ServeHTTP and ContextHandler. All request-scoped resources are released when
// it returns, including during panic unwinding; panics are not recovered here
// and therefore propagate to the caller.
func (h *Handler) handleUploadRequest(ctx context.Context, w http.ResponseWriter, r *http.Request) {
	session := newUploadSession(h.uploads.TempDir)
	defer session.cleanup()

	// Cancellation invalidates uploads/readers and closes the request body so
	// a blocked multipart read (for example from a slow client) unblocks.
	watchDone := make(chan struct{})
	defer close(watchDone)
	go func() {
		select {
		case <-ctx.Done():
			session.invalidate()
			if r.Body != nil {
				_ = r.Body.Close()
			}
		case <-watchDone:
		}
	}()

	opts, err := parseMultipartUpload(r, session)
	if err != nil {
		status := http.StatusBadRequest
		if errors.Is(err, errUploadStorage) {
			status = http.StatusInternalServerError
		}
		writeUploadProtocolError(w, status, err)
		return
	}

	h.executeRequest(ctx, w, r, opts)
}

func writeUploadProtocolError(w http.ResponseWriter, status int, err error) {
	w.Header().Set("Content-Type", "text/plain; charset=utf-8")
	w.WriteHeader(status)
	_, _ = fmt.Fprintf(w, "GraphQL multipart request rejected: %v\n", err)
}

// uploadDeclaration is one validated map entry pointing at a null slot.
type uploadDeclaration struct {
	upload *Upload
	target *uploadTarget
}

// parseMultipartUpload streams the multipart body, stages file parts, parses
// and cross-checks operations/map, and only then injects Upload values into
// the operations variables tree. It returns RequestOptions ready for the
// normal GraphQL execution path.
func parseMultipartUpload(r *http.Request, session *uploadSession) (*RequestOptions, error) {
	mr, err := r.MultipartReader()
	if err != nil {
		return nil, fmt.Errorf("invalid multipart content type: %w", err)
	}

	var (
		operationsBytes []byte
		mapBytes        []byte
		operationsCount int
		mapCount        int
		files           = make(map[string]*Upload)
	)

	for {
		part, err := mr.NextPart()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, fmt.Errorf("reading multipart stream (truncated or malformed body): %w", err)
		}

		fieldName := part.FormName()

		if partIsFile(part) {
			if _, exists := files[fieldName]; exists {
				return nil, fmt.Errorf("duplicate file field %q", fieldName)
			}
			upload, stageErr := session.stage(part.FileName(), part.Header.Get("Content-Type"), part)
			if stageErr != nil {
				return nil, stageErr
			}
			files[fieldName] = upload
			continue
		}

		value, readErr := io.ReadAll(part)
		if readErr != nil {
			return nil, fmt.Errorf("reading form field %q: %w", fieldName, readErr)
		}

		switch fieldName {
		case "operations":
			operationsCount++
			if operationsCount > 1 {
				return nil, errors.New(`"operations" field must appear exactly once`)
			}
			operationsBytes = value
		case "map":
			mapCount++
			if mapCount > 1 {
				return nil, errors.New(`"map" field must appear exactly once`)
			}
			mapBytes = value
		}
	}

	if operationsCount == 0 {
		return nil, errors.New(`missing required "operations" field`)
	}
	if mapCount == 0 {
		return nil, errors.New(`missing required "map" field`)
	}

	operations, variables, err := parseOperations(operationsBytes)
	if err != nil {
		return nil, err
	}

	pathMap, err := parseMap(mapBytes)
	if err != nil {
		return nil, err
	}

	declarations, err := associateUploads(pathMap, files, variables)
	if err != nil {
		return nil, err
	}

	// Whole-envelope correspondence succeeded: now publish the Upload values
	// into the variables tree. GraphQL is only invoked afterwards.
	for _, decl := range declarations {
		decl.target.set(decl.upload)
	}

	return &RequestOptions{
		Query:         operations.Query,
		Variables:     variables,
		OperationName: operations.OperationName,
	}, nil
}

type operationsPayload struct {
	Query         string
	OperationName string
}

// parseOperations decodes the single operations JSON object and extracts the
// variables tree used for path assignment.
func parseOperations(raw []byte) (operationsPayload, map[string]interface{}, error) {
	var doc map[string]interface{}
	if err := json.Unmarshal(raw, &doc); err != nil {
		return operationsPayload{}, nil, fmt.Errorf("invalid operations JSON: %w", err)
	}
	if doc == nil {
		return operationsPayload{}, nil, errors.New("operations must be a single JSON object")
	}

	var payload operationsPayload
	if q, ok := doc["query"]; ok && q != nil {
		query, ok := q.(string)
		if !ok {
			return operationsPayload{}, nil, errors.New("operations.query must be a string")
		}
		payload.Query = query
	}
	if op, ok := doc["operationName"]; ok && op != nil {
		name, ok := op.(string)
		if !ok {
			return operationsPayload{}, nil, errors.New("operations.operationName must be a string")
		}
		payload.OperationName = name
	}

	variables, _ := doc["variables"].(map[string]interface{})
	return payload, variables, nil
}

func parseMap(raw []byte) (map[string][]string, error) {
	var pathMap map[string][]string
	if err := json.Unmarshal(raw, &pathMap); err != nil {
		return nil, fmt.Errorf("invalid map JSON (expected object of field name to path arrays): %w", err)
	}
	if pathMap == nil {
		return nil, errors.New("map must be a JSON object")
	}
	return pathMap, nil
}

// associateUploads validates every map declaration against the received file
// parts and the original variables tree, enforces target uniqueness and
// returns the injection descriptors. Nothing is mutated here.
func associateUploads(pathMap map[string][]string, files map[string]*Upload, variables map[string]interface{}) ([]uploadDeclaration, error) {
	fieldNames := make([]string, 0, len(pathMap))
	for field := range pathMap {
		fieldNames = append(fieldNames, field)
	}
	sort.Strings(fieldNames)

	declarations := make([]uploadDeclaration, 0)
	declaredTargets := make(map[string]string) // target path -> multipart field

	for _, field := range fieldNames {
		paths := pathMap[field]
		upload, ok := files[field]
		if !ok {
			return nil, fmt.Errorf("map references file field %q but no file part was received", field)
		}
		if len(paths) == 0 {
			return nil, fmt.Errorf("map entry for file field %q must contain at least one path", field)
		}

		for _, path := range paths {
			if previous, dup := declaredTargets[path]; dup {
				return nil, fmt.Errorf("target path %q is declared for both file fields %q and %q", path, previous, field)
			}
			target, err := locateUploadTarget(variables, path)
			if err != nil {
				return nil, err
			}
			declaredTargets[path] = field
			declarations = append(declarations, uploadDeclaration{upload: upload, target: target})
		}
	}

	for field := range files {
		if _, ok := pathMap[field]; !ok {
			return nil, fmt.Errorf("file field %q was received but is not referenced by map", field)
		}
	}

	return declarations, nil
}

var arrayIndexPattern = regexp.MustCompile(`^(0|[1-9][0-9]*)$`)

// uploadTarget identifies the exact null slot inside the variables tree.
type uploadTarget struct {
	parentMap map[string]interface{}
	mapKey    string

	parentArray []interface{}
	arrayIndex  int
}

func (t *uploadTarget) set(u *Upload) {
	if t.parentMap != nil {
		t.parentMap[t.mapKey] = u
		return
	}
	t.parentArray[t.arrayIndex] = u
}

// locateUploadTarget walks a dotted path rooted at the operations.variables
// object. Rules:
//   - the path starts with the literal segment "variables" and names at least
//     one location inside it;
//   - object keys must already exist (no intermediate objects are created);
//   - array indices are "0" or a decimal integer without leading zeroes and
//     must be in range (no array holes are filled);
//   - the final location must originally be JSON null.
func locateUploadTarget(variables map[string]interface{}, path string) (*uploadTarget, error) {
	segments := strings.Split(path, ".")
	if len(segments) < 2 || segments[0] != "variables" {
		return nil, fmt.Errorf("invalid upload path %q: path must start with \"variables.\"", path)
	}

	current := interface{}(variables)
	rest := segments[1:]

	for i, segment := range rest {
		if segment == "" {
			return nil, fmt.Errorf("invalid upload path %q: empty path segment", path)
		}
		last := i == len(rest)-1

		switch container := current.(type) {
		case map[string]interface{}:
			value, exists := container[segment]
			if !exists {
				return nil, fmt.Errorf("invalid upload path %q: object key %q does not exist in variables", path, segment)
			}
			if last {
				if value != nil {
					return nil, fmt.Errorf("invalid upload path %q: target location is not JSON null", path)
				}
				return &uploadTarget{parentMap: container, mapKey: segment}, nil
			}
			current = value

		case []interface{}:
			if !arrayIndexPattern.MatchString(segment) {
				return nil, fmt.Errorf("invalid upload path %q: array index %q must be 0 or a decimal integer without leading zeroes", path, segment)
			}
			index, err := strconv.Atoi(segment)
			if err != nil || index < 0 || index >= len(container) {
				return nil, fmt.Errorf("invalid upload path %q: array index %q is out of range", path, segment)
			}
			value := container[index]
			if last {
				if value != nil {
					return nil, fmt.Errorf("invalid upload path %q: target location is not JSON null", path)
				}
				return &uploadTarget{parentArray: container, arrayIndex: index}, nil
			}
			current = value

		default:
			return nil, fmt.Errorf("invalid upload path %q: cannot descend through a non-object/non-array value", path)
		}
	}

	return nil, fmt.Errorf("invalid upload path %q: missing target", path)
}

// partIsFile reports whether a multipart part carries a filename parameter in
// its Content-Disposition, i.e. it is a file segment rather than a form field.
func partIsFile(part *multipart.Part) bool {
	_, params, err := mime.ParseMediaType(part.Header.Get("Content-Disposition"))
	if err != nil {
		return false
	}
	_, ok := params["filename"]
	return ok
}
