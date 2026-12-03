package handler_test

// Contract tests for the multipart/form-data upload entry point added to
// github.com/graphql-go/handler. All scenarios go through the production
// Handler APIs (ServeHTTP and ContextHandler) with real multipart.Writer
// requests and httptest recorders/requests.

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"net/textproto"
	"os"
	"runtime"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
	"github.com/graphql-go/handler/task_support/taskcheck"
)

const (
	pairQuery = `mutation UploadPair($cover: Upload, $copies: [Upload]) {
		uploadPair(cover: $cover, copies: $copies)
	}`
	nestedQuery = `mutation UploadNested($input: UploadInput!) {
		uploadNested(input: $input)
	}`
	singleQuery = `mutation UploadOne($file: Upload) {
		uploadOne(file: $file)
	}`
)

type uploadTestCtxKey struct{}

// mpFile describes one file segment in a multipart request.
type mpFile struct {
	field       string
	filename    string
	contentType string // empty => omit the Content-Type header on the part
	content     []byte
}

func mustMarshalOperations(t *testing.T, v map[string]interface{}) []byte {
	t.Helper()
	raw, err := json.Marshal(v)
	if err != nil {
		t.Fatalf("marshal operations: %v", err)
	}
	return raw
}

// buildMultipartRequest builds a real multipart request with multipart.Writer.
// When fileFirst is true the file segments are written before operations/map
// to exercise arbitrary part ordering. The returned raw body and content type
// allow truncation experiments.
func buildMultipartRequest(t *testing.T, target string, operationsRaw []byte, mapJSON string, files []mpFile, fileFirst bool) (*http.Request, []byte, string) {
	t.Helper()

	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)

	writeFile := func(f mpFile) {
		hdr := make(textproto.MIMEHeader)
		hdr.Set("Content-Disposition", fmt.Sprintf(`form-data; name=%q; filename=%q`, f.field, f.filename))
		if f.contentType != "" {
			hdr.Set("Content-Type", f.contentType)
		}
		pw, err := mw.CreatePart(hdr)
		if err != nil {
			t.Fatalf("CreatePart for %q: %v", f.field, err)
		}
		if _, err := pw.Write(f.content); err != nil {
			t.Fatalf("write file part %q: %v", f.field, err)
		}
	}
	writeMeta := func() {
		if len(operationsRaw) > 0 {
			if err := mw.WriteField("operations", string(operationsRaw)); err != nil {
				t.Fatalf("write operations field: %v", err)
			}
		}
		if mapJSON != "" {
			if err := mw.WriteField("map", mapJSON); err != nil {
				t.Fatalf("write map field: %v", err)
			}
		}
	}

	if fileFirst {
		for _, f := range files {
			writeFile(f)
		}
		writeMeta()
	} else {
		writeMeta()
		for _, f := range files {
			writeFile(f)
		}
	}
	if err := mw.Close(); err != nil {
		t.Fatalf("close multipart writer: %v", err)
	}

	contentType := mw.FormDataContentType()
	req := httptest.NewRequest(http.MethodPost, target, &buf)
	req.Header.Set("Content-Type", contentType)
	return req, buf.Bytes(), contentType
}

func rawMultipartRequest(contentType string, body []byte) *http.Request {
	req := httptest.NewRequest(http.MethodPost, "/graphql", bytes.NewReader(body))
	req.Header.Set("Content-Type", contentType)
	return req
}

func readUploadBytes(u *handler.Upload) ([]byte, error) {
	rc, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	return io.ReadAll(rc)
}

func dirEntryNames(t *testing.T, dir string) []string {
	t.Helper()
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("read temp dir %q: %v", dir, err)
	}
	names := make([]string, 0, len(entries))
	for _, e := range entries {
		names = append(names, e.Name())
	}
	sort.Strings(names)
	return names
}

func newUploadHandler(t *testing.T, schema *graphql.Schema, dir string, cb handler.ResultCallbackFn) *handler.Handler {
	t.Helper()
	cfg := &handler.Config{
		Schema:  schema,
		Uploads: &handler.UploadConfig{TempDir: dir},
	}
	if cb != nil {
		cfg.ResultCallbackFn = cb
	}
	return handler.New(cfg)
}

func newTestSchema(t *testing.T, queryFields, mutationFields graphql.Fields, types ...graphql.Type) *graphql.Schema {
	t.Helper()
	query := graphql.NewObject(graphql.ObjectConfig{Name: "Query", Fields: queryFields})
	mutation := graphql.NewObject(graphql.ObjectConfig{Name: "Mutation", Fields: mutationFields})
	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Query:    query,
		Mutation: mutation,
		Types:    types,
	})
	if err != nil {
		t.Fatalf("build schema: %v", err)
	}
	return &schema
}

func pingField() *graphql.Field {
	return &graphql.Field{
		Type: graphql.Int,
		Resolve: func(graphql.ResolveParams) (interface{}, error) {
			return 42, nil
		},
	}
}

func singleUploadField(calls *int32, uploads chan<- *handler.Upload) *graphql.Field {
	return &graphql.Field{
		Type: graphql.String,
		Args: graphql.FieldConfigArgument{
			"file": &graphql.ArgumentConfig{Type: handler.UploadType},
		},
		Resolve: func(p graphql.ResolveParams) (interface{}, error) {
			atomic.AddInt32(calls, 1)
			u, ok := p.Args["file"].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("file argument arrived as %T", p.Args["file"])
			}
			if uploads != nil {
				uploads <- u
			}
			data, err := readUploadBytes(u)
			if err != nil {
				return nil, err
			}
			return "one-ok:" + string(data), nil
		},
	}
}

// waitSignal waits for a channel close/send or a timeout. It replaces sleeps
// for ordering and synchronization in the concurrency tests.
func waitSignal(ch <-chan struct{}, timeout time.Duration) bool {
	select {
	case <-ch:
		return true
	case <-time.After(timeout):
		return false
	}
}

func receiveUpload(ch <-chan *handler.Upload, timeout time.Duration) (*handler.Upload, bool) {
	select {
	case u := <-ch:
		return u, true
	case <-time.After(timeout):
		return nil, false
	}
}

// waitUploadClosed polls the observable invalidation state (Open must return
// ErrUploadClosed). This waits for an asynchronous state transition rather
// than guessing with a sleep.
func waitUploadClosed(c *taskcheck.C, u *handler.Upload) bool {
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		rc, err := u.Open()
		if err != nil {
			return errors.Is(err, handler.ErrUploadClosed)
		}
		_ = rc.Close()
		runtime.Gosched()
	}
	c.Check(false, "upload did not report ErrUploadClosed within deadline")
	return false
}

// checkRejected asserts the contract for a multipart protocol failure: 400,
// plain error (not a GraphQL envelope), no resolver call and no leftover temp
// files.
func checkRejected(c *taskcheck.C, h *handler.Handler, dir string, req *http.Request, calls *int32, before int32) {
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	c.Check(rec.Code == http.StatusBadRequest, "expected HTTP 400, got %d; body=%s", rec.Code, rec.Body.String())
	c.Check(!strings.Contains(rec.Body.String(), `"errors"`), "form error must not use the GraphQL errors envelope: %s", rec.Body.String())
	c.Check(atomic.LoadInt32(calls) == before, "resolver invoked after rejected request (delta=%d)", atomic.LoadInt32(calls)-before)
	entries, err := os.ReadDir(dir)
	if err != nil {
		c.Check(false, "read temp dir %q: %v", dir, err)
		return
	}
	leftover := make([]string, 0, len(entries))
	for _, e := range entries {
		leftover = append(leftover, e.Name())
	}
	c.Check(len(leftover) == 0, "leftover temp files after rejection: %v", leftover)
}

// blockingBody is an io.ReadCloser whose Read blocks until Close is called.
// It simulates a slow/truncated client body for cancellation tests.
type blockingBody struct {
	started   chan struct{}
	startOnce sync.Once
	closed    chan struct{}
	closeOnce sync.Once
}

func newBlockingBody() *blockingBody {
	return &blockingBody{
		started: make(chan struct{}, 1),
		closed:  make(chan struct{}),
	}
}

func (b *blockingBody) Read(p []byte) (int, error) {
	b.startOnce.Do(func() { b.started <- struct{}{} })
	<-b.closed
	return 0, io.ErrClosedPipe
}

func (b *blockingBody) Close() error {
	b.closeOnce.Do(func() { close(b.closed) })
	return nil
}

// resolverGate blocks a resolver until release is closed; entered is closed
// once the resolver has reached the gate.
type resolverGate struct {
	entered chan struct{}
	once    sync.Once
	release chan struct{}
}

func newResolverGate() *resolverGate {
	return &resolverGate{entered: make(chan struct{}), release: make(chan struct{})}
}

func (g *resolverGate) enter() {
	g.once.Do(func() { close(g.entered) })
	<-g.release
}

// countGate blocks N resolvers until all N have entered, then releases all.
type countGate struct {
	mu           sync.Mutex
	enteredCount int
	need         int
	all          chan struct{}
	release      chan struct{}
	releaseOnce  sync.Once
}

func newCountGate(need int) *countGate {
	return &countGate{need: need, all: make(chan struct{}), release: make(chan struct{})}
}

func (g *countGate) enter() {
	g.mu.Lock()
	g.enteredCount++
	n := g.enteredCount
	g.mu.Unlock()
	if n == g.need {
		close(g.all)
	}
	<-g.release
}

func (g *countGate) releaseAll() {
	g.releaseOnce.Do(func() { close(g.release) })
}

// ---------------------------------------------------------------------------
// TestUploadAssociation: parsing, path association and mapping semantics.
// ---------------------------------------------------------------------------

type pairObservation struct {
	callbackCalled bool
	callbackErr    error
	requestQuery   string
	gotCover       *handler.Upload
	gotCopy        *handler.Upload
	samePointer    bool
	filename       string
	contentType    string
	size           int64
	coverBytes     []byte
	copyBytes      []byte
	interleaveOK   bool
	independentOK  bool
	duringDir      []string
}

func pairCallback(dir string, content []byte, obs *pairObservation) handler.ResultCallbackFn {
	return func(_ context.Context, p *graphql.Params, _ *graphql.Result, _ []byte) {
		obs.callbackCalled = true
		obs.requestQuery = p.RequestString

		cover, _ := p.VariableValues["cover"].(*handler.Upload)
		copies, _ := p.VariableValues["copies"].([]interface{})
		var copyU *handler.Upload
		if len(copies) == 2 {
			copyU, _ = copies[1].(*handler.Upload)
		}
		obs.gotCover, obs.gotCopy = cover, copyU
		if cover == nil || copyU == nil {
			obs.callbackErr = fmt.Errorf("callback variables did not contain both uploads: cover=%T copy=%T", p.VariableValues["cover"], copies)
			return
		}

		obs.samePointer = cover == copyU
		obs.filename = cover.Filename
		obs.contentType = cover.ContentType
		obs.size = cover.Size

		a, err := readUploadBytes(cover)
		if err != nil {
			obs.callbackErr = fmt.Errorf("read cover: %w", err)
			return
		}
		b, err := readUploadBytes(copyU)
		if err != nil {
			obs.callbackErr = fmt.Errorf("read copy: %w", err)
			return
		}
		obs.coverBytes, obs.copyBytes = a, b

		// Two independent cursors over the same staged file, interleaved.
		r1, err := cover.Open()
		if err != nil {
			obs.callbackErr = fmt.Errorf("open cover cursor: %w", err)
			return
		}
		r2, err := copyU.Open()
		if err != nil {
			obs.callbackErr = fmt.Errorf("open copy cursor: %w", err)
			_ = r1.Close()
			return
		}

		head1 := make([]byte, 5)
		n1, err := io.ReadFull(r1, head1)
		if err != nil {
			obs.callbackErr = fmt.Errorf("r1 read 5: %w", err)
			_ = r1.Close()
			_ = r2.Close()
			return
		}
		head2 := make([]byte, 3)
		n2, err := io.ReadFull(r2, head2)
		if err != nil {
			obs.callbackErr = fmt.Errorf("r2 read 3: %w", err)
			_ = r1.Close()
			_ = r2.Close()
			return
		}
		next1 := make([]byte, 2)
		n1b, err := io.ReadFull(r1, next1)
		if err != nil {
			obs.callbackErr = fmt.Errorf("r1 read 2: %w", err)
			_ = r1.Close()
			_ = r2.Close()
			return
		}
		obs.interleaveOK = n1 == 5 && n2 == 3 && n1b == 2 &&
			bytes.Equal(head1, content[:5]) &&
			bytes.Equal(head2, content[:3]) &&
			bytes.Equal(next1, content[5:7])

		if err := r1.Close(); err != nil {
			obs.callbackErr = fmt.Errorf("close r1: %w", err)
		}
		rest, err := io.ReadAll(r2)
		if err != nil {
			obs.callbackErr = fmt.Errorf("r2 rest after r1 close: %w", err)
		}
		_ = r2.Close()
		obs.independentOK = err == nil && bytes.Equal(append(append([]byte{}, head2...), rest...), content)

		entries, readErr := os.ReadDir(dir)
		if readErr == nil {
			for _, e := range entries {
				obs.duringDir = append(obs.duringDir, e.Name())
			}
		}
	}
}

func TestUploadAssociation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		dir := t.TempDir()

		nestedInput := graphql.NewInputObject(graphql.InputObjectConfig{
			Name: "UploadInput",
			Fields: graphql.InputObjectConfigFieldMap{
				"cover":  &graphql.InputObjectFieldConfig{Type: handler.UploadType},
				"copies": &graphql.InputObjectFieldConfig{Type: graphql.NewList(handler.UploadType)},
			},
		})

		var pairCalls, nestedCalls int32

		schema := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"uploadPair": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&pairCalls, 1)
						cover, ok := p.Args["cover"].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("cover arrived as %T", p.Args["cover"])
						}
						copies, ok := p.Args["copies"].([]interface{})
						if !ok || len(copies) != 2 {
							return nil, fmt.Errorf("copies arrived as %#v", p.Args["copies"])
						}
						second, ok := copies[1].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("copies[1] arrived as %T", copies[1])
						}
						a, err := readUploadBytes(cover)
						if err != nil {
							return nil, err
						}
						b, err := readUploadBytes(second)
						if err != nil {
							return nil, err
						}
						if !bytes.Equal(a, b) {
							return nil, errors.New("the two references read different bytes")
						}
						return fmt.Sprintf("pair-ok size=%d", cover.Size), nil
					},
				},
				"uploadNested": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"input": &graphql.ArgumentConfig{Type: nestedInput},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&nestedCalls, 1)
						input, ok := p.Args["input"].(map[string]interface{})
						if !ok {
							return nil, fmt.Errorf("input arrived as %T", p.Args["input"])
						}
						cover, ok := input["cover"].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("input.cover arrived as %T", input["cover"])
						}
						copies, ok := input["copies"].([]interface{})
						if !ok || len(copies) != 1 {
							return nil, fmt.Errorf("input.copies arrived as %#v", input["copies"])
						}
						first, ok := copies[0].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("input.copies[0] arrived as %T", copies[0])
						}
						a, err := readUploadBytes(cover)
						if err != nil {
							return nil, err
						}
						b, err := readUploadBytes(first)
						if err != nil {
							return nil, err
						}
						if len(a) != 0 || len(b) != 0 || cover.Size != 0 || first.Size != 0 {
							return nil, fmt.Errorf("empty file size mismatch cover=%d first=%d", cover.Size, first.Size)
						}
						return "nested-ok", nil
					},
				},
			},
			handler.UploadType, nestedInput,
		)

		// --- Scenario A: file arrives first, canonical double reference,
		// custom part Content-Type and a client filename that must not be
		// used for storage. A bogus URL query must be ignored.
		pairContent := bytes.Repeat([]byte("UPLOAD-CONTENT-0123456789-"), 200)
		obsA := &pairObservation{}
		hFlat := newUploadHandler(t, schema, dir, pairCallback(dir, pairContent, obsA))

		opsA := mustMarshalOperations(t, map[string]interface{}{
			"query":         pairQuery,
			"operationName": "",
			"variables":     map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}},
		})
		mapA := `{"f":["variables.cover","variables.copies.1"]}`
		reqA, _, _ := buildMultipartRequest(t,
			"/graphql?query=%7Burl_query_must_be_ignored%7D",
			opsA, mapA,
			[]mpFile{{
				field:       "f",
				filename:    "client-supplied-name.txt",
				contentType: "application/x-test-part",
				content:     pairContent,
			}},
			true, // file segment first
		)
		recA := httptest.NewRecorder()
		hFlat.ServeHTTP(recA, reqA)

		c.Check(recA.Code == http.StatusOK, "association A status=%d body=%s", recA.Code, recA.Body.String())
		c.Check(strings.Contains(recA.Body.String(), "pair-ok"), "association A response missing resolver result: %s", recA.Body.String())
		c.Check(atomic.LoadInt32(&pairCalls) == 1, "pair resolver calls=%d want 1", atomic.LoadInt32(&pairCalls))
		c.Check(obsA.callbackCalled, "ResultCallbackFn was not invoked")
		c.Check(obsA.callbackErr == nil, "callback observation failed: %v", obsA.callbackErr)
		c.Check(obsA.requestQuery == pairQuery, "URL query bypassed operations; executed %q", obsA.requestQuery)
		c.Check(obsA.samePointer, "both paths received different *Upload values")
		c.Check(obsA.filename == "client-supplied-name.txt", "Filename metadata=%q", obsA.filename)
		c.Check(obsA.contentType == "application/x-test-part", "ContentType not preserved verbatim: %q", obsA.contentType)
		c.Check(obsA.size == int64(len(pairContent)), "Size=%d want %d", obsA.size, len(pairContent))
		c.Check(bytes.Equal(obsA.coverBytes, pairContent), "cover bytes differ from uploaded content")
		c.Check(bytes.Equal(obsA.copyBytes, pairContent), "copies.1 bytes differ from uploaded content")
		c.Check(obsA.interleaveOK, "interleaved independent cursor reads did not match offsets")
		c.Check(obsA.independentOK, "closing one cursor affected the other reference")
		c.Check(len(obsA.duringDir) == 1 &&
			strings.HasPrefix(obsA.duringDir[0], "graphql-upload-") &&
			!strings.Contains(obsA.duringDir[0], "client-supplied-name"),
			"staging entries during request=%v (want one random graphql-upload-* name)", obsA.duringDir)
		c.Check(len(dirEntryNames(t, dir)) == 0, "temp dir not cleaned after scenario A: %v", dirEntryNames(t, dir))

		// --- Scenario B: nested input object + list conversion, empty file,
		// part without Content-Type (metadata must default to ""), explicit
		// ContextHandler entry point.
		var nestedObs struct {
			called      bool
			err         error
			same        bool
			contentType string
			size        int64
			emptyReadOK bool
		}
		hNested := newUploadHandler(t, schema, dir, func(_ context.Context, p *graphql.Params, _ *graphql.Result, _ []byte) {
			nestedObs.called = true
			input, _ := p.VariableValues["input"].(map[string]interface{})
			cover, _ := input["cover"].(*handler.Upload)
			copies, _ := input["copies"].([]interface{})
			if cover == nil || len(copies) != 1 {
				nestedObs.err = fmt.Errorf("nested vars shape %#v", p.VariableValues)
				return
			}
			first, _ := copies[0].(*handler.Upload)
			if first == nil {
				nestedObs.err = errors.New("copies[0] is not *Upload")
				return
			}
			nestedObs.same = cover == first
			nestedObs.contentType = cover.ContentType
			nestedObs.size = cover.Size
			data, err := readUploadBytes(cover)
			if err != nil {
				nestedObs.err = err
				return
			}
			nestedObs.emptyReadOK = len(data) == 0
			rc, err := first.Open()
			if err != nil {
				nestedObs.err = err
				return
			}
			n, err := rc.Read(make([]byte, 4))
			_ = rc.Close()
			if err != io.EOF || n != 0 {
				nestedObs.err = fmt.Errorf("empty upload read n=%d err=%v", n, err)
			}
		})

		opsB := mustMarshalOperations(t, map[string]interface{}{
			"query": nestedQuery,
			"variables": map[string]interface{}{
				"input": map[string]interface{}{
					"cover":  nil,
					"copies": []interface{}{nil},
				},
			},
		})
		mapB := `{"e":["variables.input.cover","variables.input.copies.0"]}`
		reqB, _, _ := buildMultipartRequest(t, "/graphql", opsB, mapB,
			[]mpFile{{field: "e", filename: "empty.dat", content: nil}}, false)
		recB := httptest.NewRecorder()
		hNested.ContextHandler(context.Background(), recB, reqB)

		c.Check(recB.Code == http.StatusOK, "nested scenario status=%d body=%s", recB.Code, recB.Body.String())
		c.Check(strings.Contains(recB.Body.String(), "nested-ok"), "nested resolver result missing: %s", recB.Body.String())
		c.Check(atomic.LoadInt32(&nestedCalls) == 1, "nested resolver calls=%d want 1", atomic.LoadInt32(&nestedCalls))
		c.Check(nestedObs.called && nestedObs.err == nil, "nested callback observation: called=%v err=%v", nestedObs.called, nestedObs.err)
		c.Check(nestedObs.same, "nested double reference did not share one *Upload")
		c.Check(nestedObs.contentType == "", "missing part Content-Type must be preserved as empty, got %q", nestedObs.contentType)
		c.Check(nestedObs.size == 0 && nestedObs.emptyReadOK, "empty file metadata/read: size=%d readOK=%v", nestedObs.size, nestedObs.emptyReadOK)
		c.Check(len(dirEntryNames(t, dir)) == 0, "temp dir not cleaned after scenario B: %v", dirEntryNames(t, dir))

		// --- Negative association cases: every one must be 400 with zero
		// resolver calls and no leftover files.
		beforePair := atomic.LoadInt32(&pairCalls)

		// missing file part for a map key
		reqMissing, _, ctMissing := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"ghost":["variables.cover"]}`, nil, false)
		checkRejected(c, hFlat, dir, reqMissing, &pairCalls, beforePair)
		_ = ctMissing

		// extra file not referenced by map
		reqExtra, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":["variables.cover"]}`,
			[]mpFile{
				{field: "f", filename: "f.txt", content: []byte("f")},
				{field: "g", filename: "g.txt", content: []byte("g")},
			}, false)
		checkRejected(c, hFlat, dir, reqExtra, &pairCalls, beforePair)

		// duplicate file field name
		reqDupFile, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":["variables.cover"]}`,
			[]mpFile{
				{field: "f", filename: "first.txt", content: []byte("one")},
				{field: "f", filename: "second.txt", content: []byte("two")},
			}, false)
		checkRejected(c, hFlat, dir, reqDupFile, &pairCalls, beforePair)

		// same target declared twice inside one map list
		reqDupTargetList, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":["variables.cover","variables.cover"]}`,
			[]mpFile{{field: "f", filename: "f.txt", content: []byte("x")}}, false)
		checkRejected(c, hFlat, dir, reqDupTargetList, &pairCalls, beforePair)

		// same target declared by two different file fields
		reqDupTargetCross, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":["variables.cover"],"g":["variables.cover"]}`,
			[]mpFile{
				{field: "f", filename: "f.txt", content: []byte("f")},
				{field: "g", filename: "g.txt", content: []byte("g")},
			}, false)
		checkRejected(c, hFlat, dir, reqDupTargetCross, &pairCalls, beforePair)

		// invalid operations JSON
		reqBadOps, _, _ := buildMultipartRequest(t, "/graphql",
			[]byte("{this is not json"),
			`{"f":["variables.cover"]}`,
			[]mpFile{{field: "f", filename: "f.txt", content: []byte("x")}}, false)
		checkRejected(c, hFlat, dir, reqBadOps, &pairCalls, beforePair)

		// invalid map JSON
		reqBadMap, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{not json`,
			[]mpFile{{field: "f", filename: "f.txt", content: []byte("x")}}, false)
		checkRejected(c, hFlat, dir, reqBadMap, &pairCalls, beforePair)

		// map value is not an array of strings
		reqMapShape, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":"variables.cover"}`,
			[]mpFile{{field: "f", filename: "f.txt", content: []byte("x")}}, false)
		checkRejected(c, hFlat, dir, reqMapShape, &pairCalls, beforePair)

		// operations field appears twice
		var dupOpsBuf bytes.Buffer
		dupOpsMW := multipart.NewWriter(&dupOpsBuf)
		validOps := mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}})
		if err := dupOpsMW.WriteField("operations", string(validOps)); err != nil {
			t.Fatal(err)
		}
		if err := dupOpsMW.WriteField("operations", string(validOps)); err != nil {
			t.Fatal(err)
		}
		if err := dupOpsMW.WriteField("map", `{"f":["variables.cover"]}`); err != nil {
			t.Fatal(err)
		}
		dupOpsPart, err := dupOpsMW.CreateFormFile("f", "f.txt")
		if err != nil {
			t.Fatal(err)
		}
		if _, err := dupOpsPart.Write([]byte("x")); err != nil {
			t.Fatal(err)
		}
		if err := dupOpsMW.Close(); err != nil {
			t.Fatal(err)
		}
		checkRejected(c, hFlat, dir, rawMultipartRequest(dupOpsMW.FormDataContentType(), dupOpsBuf.Bytes()), &pairCalls, beforePair)

		// map field appears twice
		var dupMapBuf bytes.Buffer
		dupMapMW := multipart.NewWriter(&dupMapBuf)
		if err := dupMapMW.WriteField("operations", string(validOps)); err != nil {
			t.Fatal(err)
		}
		if err := dupMapMW.WriteField("map", `{"f":["variables.cover"]}`); err != nil {
			t.Fatal(err)
		}
		if err := dupMapMW.WriteField("map", `{"f":["variables.cover"]}`); err != nil {
			t.Fatal(err)
		}
		dupMapPart, err := dupMapMW.CreateFormFile("f", "f.txt")
		if err != nil {
			t.Fatal(err)
		}
		if _, err := dupMapPart.Write([]byte("x")); err != nil {
			t.Fatal(err)
		}
		if err := dupMapMW.Close(); err != nil {
			t.Fatal(err)
		}
		checkRejected(c, hFlat, dir, rawMultipartRequest(dupMapMW.FormDataContentType(), dupMapBuf.Bytes()), &pairCalls, beforePair)

		// Bad path grammar / resolution table.
		pathCases := []struct {
			name      string
			path      string
			variables map[string]interface{}
		}{
			{"missing variables prefix", "query.cover", map[string]interface{}{"cover": nil}},
			{"missing object key", "variables.nope", map[string]interface{}{"cover": nil}},
			{"leading-zero index 01", "variables.copies.01", map[string]interface{}{"copies": []interface{}{nil, nil}}},
			{"double-zero index", "variables.copies.00", map[string]interface{}{"copies": []interface{}{nil, nil}}},
			{"index out of range", "variables.copies.3", map[string]interface{}{"copies": []interface{}{nil}}},
			{"negative index", "variables.copies.-1", map[string]interface{}{"copies": []interface{}{nil, nil}}},
			{"descend into null", "variables.cover.0", map[string]interface{}{"cover": nil}},
			{"final slot is a string", "variables.cover", map[string]interface{}{"cover": "not-null"}},
			{"final slot is an array", "variables.copies", map[string]interface{}{"copies": []interface{}{nil}}},
			{"bare variables path", "variables", map[string]interface{}{}},
			{"empty segment", "variables.", map[string]interface{}{"cover": nil}},
			{"descend through string", "variables.name.child", map[string]interface{}{"name": "abc"}},
			{"index on object as missing key", "variables.cover.0", map[string]interface{}{"cover": map[string]interface{}{"other": nil}}},
		}
		for _, tc := range pathCases {
			mapRaw, mErr := json.Marshal(map[string][]string{"f": {tc.path}})
			if mErr != nil {
				t.Fatalf("marshal map for %s: %v", tc.name, mErr)
			}
			reqPath, _, _ := buildMultipartRequest(t, "/graphql",
				mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": tc.variables}),
				string(mapRaw),
				[]mpFile{{field: "f", filename: "f.txt", content: []byte("x")}}, false)
			rec := httptest.NewRecorder()
			hFlat.ServeHTTP(rec, reqPath)
			c.Check(rec.Code == http.StatusBadRequest, "path case %q (%s): status=%d body=%s", tc.name, tc.path, rec.Code, rec.Body.String())
			c.Check(atomic.LoadInt32(&pairCalls) == beforePair, "path case %q invoked resolver", tc.name)
			c.Check(len(dirEntryNames(t, dir)) == 0, "path case %q left temp files: %v", tc.name, dirEntryNames(t, dir))
		}

		// Truncated multipart body (cut inside a large file segment).
		bigContent := bytes.Repeat([]byte("T"), 65536)
		reqTrunc, rawTrunc, ctTrunc := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": pairQuery, "variables": map[string]interface{}{"cover": nil}}),
			`{"f":["variables.cover"]}`,
			[]mpFile{{field: "f", filename: "big.bin", contentType: "application/octet-stream", content: bigContent}}, false)
		cut := rawTrunc[:len(rawTrunc)*2/5]
		reqCut := rawMultipartRequest(ctTrunc, cut)
		checkRejected(c, hFlat, dir, reqCut, &pairCalls, beforePair)
		_ = reqTrunc
	})
}

// ---------------------------------------------------------------------------
// TestUploadLifetime: reader cursors, callback lifetime, cleanup on errors and
// panics, cancellation interleaving and post-request invalidation.
// ---------------------------------------------------------------------------

func TestUploadLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- 1. Upload stays readable inside the callback; a reader left
		// open by the callback is closed and invalidated at Handler return;
		// the temp file is deleted.
		dir1 := t.TempDir()
		var calls1 int32
		uCh1 := make(chan *handler.Upload, 1)
		var leakedReader io.ReadCloser
		var callbackBytes []byte
		var callbackErr error
		schema1 := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{"uploadOne": singleUploadField(&calls1, uCh1)},
			handler.UploadType)
		h1 := newUploadHandler(t, schema1, dir1, func(_ context.Context, p *graphql.Params, _ *graphql.Result, _ []byte) {
			u, _ := p.VariableValues["file"].(*handler.Upload)
			if u == nil {
				callbackErr = errors.New("callback missing *Upload")
				return
			}
			rc, err := u.Open()
			if err != nil {
				callbackErr = err
				return
			}
			callbackBytes, err = io.ReadAll(rc)
			if err != nil {
				callbackErr = err
				return
			}
			leakedReader = rc // intentionally not closed by the callback
		})
		content1 := []byte("lifetime-callback-readable-0001")
		req1, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": singleQuery, "variables": map[string]interface{}{"file": nil}}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "life.txt", contentType: "text/plain", content: content1}}, false)
		rec1 := httptest.NewRecorder()
		h1.ServeHTTP(rec1, req1)

		u1, ok := receiveUpload(uCh1, 5*time.Second)
		c.Check(ok && u1 != nil, "resolver did not publish upload")
		c.Check(rec1.Code == http.StatusOK, "lifetime callback scenario status=%d body=%s", rec1.Code, rec1.Body.String())
		c.Check(strings.Contains(rec1.Body.String(), "one-ok:lifetime-callback-readable-0001"), "resolver response: %s", rec1.Body.String())
		c.Check(callbackErr == nil, "callback read error: %v", callbackErr)
		c.Check(bytes.Equal(callbackBytes, content1), "callback did not read original bytes")
		if u1 != nil {
			_, err := u1.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "Open after return error=%v want ErrUploadClosed", err)
		}
		if leakedReader != nil {
			n, err := leakedReader.Read(make([]byte, 8))
			c.Check(errors.Is(err, handler.ErrUploadClosed), "leaked reader Read after return n=%d err=%v want ErrUploadClosed", n, err)
			c.Check(leakedReader.Close() == nil, "first Close of leaked reader failed")
			c.Check(leakedReader.Close() == nil, "second Close of leaked reader must be safe")
		}
		c.Check(len(dirEntryNames(t, dir1)) == 0, "temp dir not reclaimed after callback scenario: %v", dirEntryNames(t, dir1))
		c.Check(atomic.LoadInt32(&calls1) == 1, "calls1=%d", calls1)

		// --- 2. Resolver returning an error uses the GraphQL envelope and
		// still releases all upload resources.
		dir2 := t.TempDir()
		var calls2 int32
		uCh2 := make(chan *handler.Upload, 1)
		schema2 := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"uploadBoom": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&calls2, 1)
						u := p.Args["file"].(*handler.Upload)
						uCh2 <- u
						if _, err := readUploadBytes(u); err != nil {
							return nil, err
						}
						return nil, errors.New("resolver-boom")
					},
				},
			},
			handler.UploadType)
		h2 := newUploadHandler(t, schema2, dir2, nil)
		req2, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{
				"query":     `mutation Boom($file: Upload) { uploadBoom(file: $file) }`,
				"variables": map[string]interface{}{"file": nil},
			}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "boom.txt", content: []byte("boom-bytes")}}, false)
		rec2 := httptest.NewRecorder()
		h2.ServeHTTP(rec2, req2)
		u2, ok := receiveUpload(uCh2, 5*time.Second)
		c.Check(ok, "boom resolver did not publish upload")
		c.Check(rec2.Code == http.StatusOK, "GraphQL resolver errors keep HTTP 200, got %d", rec2.Code)
		c.Check(strings.Contains(rec2.Body.String(), `"errors"`), "missing GraphQL errors envelope: %s", rec2.Body.String())
		c.Check(strings.Contains(rec2.Body.String(), "resolver-boom"), "resolver error message missing: %s", rec2.Body.String())
		if u2 != nil {
			_, err := u2.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "Open after resolver error: %v", err)
		}
		c.Check(len(dirEntryNames(t, dir2)) == 0, "temp dir leaked after resolver error: %v", dirEntryNames(t, dir2))
		c.Check(atomic.LoadInt32(&calls2) == 1, "calls2=%d", calls2)

		// --- 3. A panic from the callback unwinds through the handler,
		// cleanup still runs and the panic propagates (not turned into a
		// success response).
		dir3 := t.TempDir()
		var calls3 int32
		uCh3 := make(chan *handler.Upload, 1)
		var panicReader io.ReadCloser
		schema3 := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{"uploadOne": singleUploadField(&calls3, uCh3)},
			handler.UploadType)
		h3 := newUploadHandler(t, schema3, dir3, func(_ context.Context, p *graphql.Params, _ *graphql.Result, _ []byte) {
			u, _ := p.VariableValues["file"].(*handler.Upload)
			rc, err := u.Open()
			if err != nil {
				panic(err)
			}
			if _, err := io.Copy(io.Discard, rc); err != nil {
				panic(err)
			}
			panicReader = rc // leave open so cleanup must close it
			panic("callback-panic-sentinel")
		})
		req3, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{"query": singleQuery, "variables": map[string]interface{}{"file": nil}}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "panic.txt", content: []byte("panic-bytes")}}, false)
		rec3 := httptest.NewRecorder()
		var recovered interface{}
		func() {
			defer func() { recovered = recover() }()
			h3.ServeHTTP(rec3, req3)
		}()
		u3, ok := receiveUpload(uCh3, 5*time.Second)
		c.Check(ok, "panic scenario resolver did not publish upload")
		c.Check(recovered != nil && fmt.Sprint(recovered) == "callback-panic-sentinel",
			"panic must propagate unchanged, recovered=%v", recovered)
		if u3 != nil {
			_, err := u3.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "Open after panic cleanup: %v", err)
		}
		if panicReader != nil {
			n, err := panicReader.Read(make([]byte, 4))
			c.Check(errors.Is(err, handler.ErrUploadClosed), "reader after panic cleanup n=%d err=%v", n, err)
			c.Check(panicReader.Close() == nil, "Close after panic cleanup failed")
		}
		c.Check(len(dirEntryNames(t, dir3)) == 0, "temp dir leaked after panic: %v", dirEntryNames(t, dir3))
		c.Check(atomic.LoadInt32(&calls3) == 1, "calls3=%d", calls3)

		// --- 4. Context cancellation while the request body is still being
		// read unblocks the parse via closing the body and yields 400.
		dir4 := t.TempDir()
		var calls4 int32
		schema4 := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{"uploadOne": singleUploadField(&calls4, nil)},
			handler.UploadType)
		h4 := newUploadHandler(t, schema4, dir4, nil)

		slowBody := newBlockingBody()
		req4 := httptest.NewRequest(http.MethodPost, "/graphql", slowBody)
		req4.Header.Set("Content-Type", "multipart/form-data; boundary=blocking-boundary-123")
		ctx4, cancel4 := context.WithCancel(context.Background())
		defer cancel4()
		rec4 := httptest.NewRecorder()
		done4 := make(chan struct{})
		go func() {
			h4.ContextHandler(ctx4, rec4, req4)
			close(done4)
		}()
		c.Check(waitSignal(slowBody.started, 5*time.Second), "blocking body Read never started")
		cancel4()
		c.Check(waitSignal(done4, 5*time.Second), "handler did not return after parse-phase cancellation")
		c.Check(rec4.Code == http.StatusBadRequest, "parse cancel status=%d body=%s", rec4.Code, rec4.Body.String())
		c.Check(atomic.LoadInt32(&calls4) == 0, "resolver ran during parse-phase cancellation")
		c.Check(len(dirEntryNames(t, dir4)) == 0, "temp dir after parse cancel: %v", dirEntryNames(t, dir4))
		_ = slowBody.Close() // idempotent

		// --- 5. Cancellation while the resolver is waiting: the Upload and
		// all readers invalidate; Open/Read interleave with cancellation and
		// must either complete a valid operation or return ErrUploadClosed.
		dir5 := t.TempDir()
		var calls5 int32
		gate5 := newResolverGate()
		uCh5 := make(chan *handler.Upload, 1)
		schema5 := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"blockUpload": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&calls5, 1)
						u := p.Args["file"].(*handler.Upload)
						uCh5 <- u
						gate5.enter()
						return "released", nil
					},
				},
			},
			handler.UploadType)
		h5 := newUploadHandler(t, schema5, dir5, nil)

		stormContent := bytes.Repeat([]byte("cancel-storm-content-0123456789-"), 16)
		req5, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{
				"query":     `mutation Block($file: Upload) { blockUpload(file: $file) }`,
				"variables": map[string]interface{}{"file": nil},
			}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "storm.bin", contentType: "application/octet-stream", content: stormContent}}, false)
		ctx5, cancel5 := context.WithCancel(context.Background())
		defer cancel5()
		req5 = req5.WithContext(ctx5)
		rec5 := httptest.NewRecorder()
		done5 := make(chan struct{})
		go func() {
			h5.ServeHTTP(rec5, req5)
			close(done5)
		}()

		c.Check(waitSignal(gate5.entered, 5*time.Second), "blocked resolver never entered")
		u5, ok := receiveUpload(uCh5, 5*time.Second)
		c.Check(ok && u5 != nil, "blocked resolver did not publish upload")
		if u5 == nil {
			close(gate5.release)
			return
		}

		preReader, err := u5.Open()
		c.Check(err == nil, "Open before cancel failed: %v", err)
		preHead := make([]byte, 5)
		nPre, err := io.ReadFull(preReader, preHead)
		c.Check(err == nil && nPre == 5 && string(preHead) == string(stormContent[:5]), "pre-cancel reader cursor: n=%d err=%v", nPre, err)

		// Open/Read storm racing the cancellation. Every outcome must be a
		// complete correct read or ErrUploadClosed -- never another error and
		// never a usable handle after invalidation.
		var storm sync.WaitGroup
		for i := 0; i < 24; i++ {
			storm.Add(1)
			go func() {
				defer storm.Done()
				for j := 0; j < 10; j++ {
					rc, openErr := u5.Open()
					if openErr != nil {
						c.Check(errors.Is(openErr, handler.ErrUploadClosed), "storm Open unexpected error: %v", openErr)
						continue
					}
					data, readErr := io.ReadAll(rc)
					closeErr := rc.Close()
					if readErr != nil {
						c.Check(errors.Is(readErr, handler.ErrUploadClosed), "storm Read unexpected error: %v", readErr)
					} else {
						c.Check(bytes.Equal(data, stormContent), "storm read returned wrong bytes (len=%d)", len(data))
					}
					c.Check(closeErr == nil, "storm reader Close: %v", closeErr)
				}
			}()
		}

		cancel5()
		storm.Wait()

		c.Check(waitUploadClosed(c, u5), "upload not invalidated after context cancel")

		n, readErr := preReader.Read(make([]byte, 16))
		c.Check(errors.Is(readErr, handler.ErrUploadClosed), "pre-existing reader after cancel n=%d err=%v want ErrUploadClosed", n, readErr)
		c.Check(preReader.Close() == nil, "pre reader first Close failed")
		c.Check(preReader.Close() == nil, "pre reader repeated Close must be safe")

		close(gate5.release)
		c.Check(waitSignal(done5, 5*time.Second), "handler did not finish after resolver release")
		c.Check(rec5.Code == http.StatusOK, "canceled request still answers through GraphQL layer: code=%d", rec5.Code)
		c.Check(strings.Contains(rec5.Body.String(), `"errors"`), "cancel result should carry GraphQL errors: %s", rec5.Body.String())
		c.Check(len(dirEntryNames(t, dir5)) == 0, "temp dir leaked after cancellation: %v", dirEntryNames(t, dir5))
		c.Check(atomic.LoadInt32(&calls5) == 1, "block resolver calls=%d", calls5)
	})
}

// ---------------------------------------------------------------------------
// TestUploadHTTP: end-to-end HTTP wiring, both entry points, two error levels,
// callback reads, concurrent request isolation and post-response invalidation.
// ---------------------------------------------------------------------------

func TestUploadHTTP(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Happy path through ServeHTTP: one attachment to two variables,
		// resolver reads both references and returns the original bytes.
		dirHTTP := t.TempDir()
		var echoCalls int32
		echoSchema := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"uploadPairEcho": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&echoCalls, 1)
						cover := p.Args["cover"].(*handler.Upload)
						copies := p.Args["copies"].([]interface{})
						second := copies[1].(*handler.Upload)
						a, err := readUploadBytes(cover)
						if err != nil {
							return nil, err
						}
						b, err := readUploadBytes(second)
						if err != nil {
							return nil, err
						}
						if !bytes.Equal(a, b) {
							return nil, errors.New("double reference content mismatch")
						}
						return string(a), nil
					},
				},
			},
			handler.UploadType)
		hHTTP := newUploadHandler(t, echoSchema, dirHTTP, nil)

		echoContent := bytes.Repeat([]byte("http-echo-content-0123456789-"), 64)
		echoOps := mustMarshalOperations(t, map[string]interface{}{
			"query": `mutation Echo($cover: Upload, $copies: [Upload]) {
				uploadPairEcho(cover: $cover, copies: $copies)
			}`,
			"variables": map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}},
		})
		echoMap := `{"f":["variables.cover","variables.copies.1"]}`
		reqEcho, _, _ := buildMultipartRequest(t, "/graphql", echoOps, echoMap,
			[]mpFile{{field: "f", filename: "echo.bin", contentType: "application/octet-stream", content: echoContent}}, false)
		recEcho := httptest.NewRecorder()
		hHTTP.ServeHTTP(recEcho, reqEcho)

		c.Check(recEcho.Code == http.StatusOK, "echo status=%d body=%s", recEcho.Code, recEcho.Body.String())
		c.Check(strings.HasPrefix(recEcho.Header().Get("Content-Type"), "application/json"), "response Content-Type=%q", recEcho.Header().Get("Content-Type"))
		var echoOut struct {
			Data struct {
				UploadPairEcho string `json:"uploadPairEcho"`
			} `json:"data"`
			Errors []json.RawMessage `json:"errors"`
		}
		c.Check(json.Unmarshal(recEcho.Body.Bytes(), &echoOut) == nil, "echo response is valid JSON: %s", recEcho.Body.String())
		c.Check(len(echoOut.Errors) == 0, "echo response has GraphQL errors: %s", recEcho.Body.String())
		c.Check(echoOut.Data.UploadPairEcho == string(echoContent), "echoed content mismatch (got %d bytes)", len(echoOut.Data.UploadPairEcho))
		c.Check(atomic.LoadInt32(&echoCalls) == 1, "echo calls=%d", echoCalls)
		c.Check(len(dirEntryNames(t, dirHTTP)) == 0, "echo temp dir leaked: %v", dirEntryNames(t, dirHTTP))

		// The JSON path keeps working on a handler with uploads enabled.
		jsonReq := httptest.NewRequest(http.MethodPost, "/graphql",
			bytes.NewReader(mustMarshalOperations(t, map[string]interface{}{"query": "{ ping }"})))
		jsonReq.Header.Set("Content-Type", "application/json")
		jsonRec := httptest.NewRecorder()
		hHTTP.ServeHTTP(jsonRec, jsonReq)
		c.Check(jsonRec.Code == http.StatusOK && strings.Contains(jsonRec.Body.String(), `"ping":42`),
			"JSON request with uploads enabled: code=%d body=%s", jsonRec.Code, jsonRec.Body.String())

		// --- Explicit ContextHandler carries a caller context into resolvers
		// for the multipart production path.
		dirCtx := t.TempDir()
		var ctxCalls int32
		ctxSchema := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"uploadCtx": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&ctxCalls, 1)
						u := p.Args["file"].(*handler.Upload)
						data, err := readUploadBytes(u)
						if err != nil {
							return nil, err
						}
						return fmt.Sprintf("ctx=%v|%s", p.Context.Value(uploadTestCtxKey{}), string(data)), nil
					},
				},
			},
			handler.UploadType)
		hCtx := newUploadHandler(t, ctxSchema, dirCtx, nil)
		ctxContent := []byte("context-propagated-bytes")
		reqCtx, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{
				"query":     `mutation Ctx($file: Upload) { uploadCtx(file: $file) }`,
				"variables": map[string]interface{}{"file": nil},
			}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "ctx.txt", content: ctxContent}}, false)
		ctxRec := httptest.NewRecorder()
		ctx := context.WithValue(context.Background(), uploadTestCtxKey{}, "marker-73")
		hCtx.ContextHandler(ctx, ctxRec, reqCtx)
		c.Check(ctxRec.Code == http.StatusOK, "context scenario status=%d body=%s", ctxRec.Code, ctxRec.Body.String())
		c.Check(strings.Contains(ctxRec.Body.String(), "ctx=marker-73"), "context value not propagated: %s", ctxRec.Body.String())
		c.Check(strings.Contains(ctxRec.Body.String(), string(ctxContent)), "upload bytes missing from context response: %s", ctxRec.Body.String())
		c.Check(atomic.LoadInt32(&ctxCalls) == 1, "ctx calls=%d", ctxCalls)

		// --- Two concurrent requests share one Handler and one TempDir; they
		// must be isolated, and the sentinel file in TempDir must survive.
		dirIso := t.TempDir()
		sentinel := []byte("sentinel-keep-this-file")
		c.Check(os.WriteFile(dirIso+"/keep.txt", sentinel, 0o644) == nil, "write sentinel")
		isoGate := newCountGate(2)
		var isoCalls int32
		isoUploads := make(chan *handler.Upload, 2)
		isoSchema := newTestSchema(t,
			graphql.Fields{"ping": pingField()},
			graphql.Fields{
				"isoUpload": {
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&isoCalls, 1)
						u := p.Args["file"].(*handler.Upload)
						isoUploads <- u
						data, err := readUploadBytes(u)
						if err != nil {
							return nil, err
						}
						isoGate.enter()
						return "iso-echo:" + string(data), nil
					},
				},
			},
			handler.UploadType)
		hIso := newUploadHandler(t, isoSchema, dirIso, nil)

		contentA := bytes.Repeat([]byte("ALPHA-ISOLATION-CONTENT-"), 32)
		contentB := bytes.Repeat([]byte("BETA-ISOLATION-CONTENT-"), 32)
		buildIsoReq := func(content []byte, name string) *http.Request {
			req, _, _ := buildMultipartRequest(t, "/graphql",
				mustMarshalOperations(t, map[string]interface{}{
					"query":     `mutation Iso($file: Upload) { isoUpload(file: $file) }`,
					"variables": map[string]interface{}{"file": nil},
				}),
				`{"f":["variables.file"]}`,
				[]mpFile{{field: "f", filename: name, contentType: "application/octet-stream", content: content}}, false)
			return req
		}
		recA := httptest.NewRecorder()
		recB := httptest.NewRecorder()
		doneA := make(chan struct{})
		doneB := make(chan struct{})
		go func() { hIso.ServeHTTP(recA, buildIsoReq(contentA, "a.bin")); close(doneA) }()
		go func() { hIso.ServeHTTP(recB, buildIsoReq(contentB, "b.bin")); close(doneB) }()

		c.Check(waitSignal(isoGate.all, 5*time.Second), "both isolated resolvers did not enter")
		// While both are in flight: exactly two random temp files plus the
		// pre-existing sentinel.
		liveNames := dirEntryNames(t, dirIso)
		tempCount := 0
		for _, n := range liveNames {
			if strings.HasPrefix(n, "graphql-upload-") {
				tempCount++
			}
		}
		c.Check(tempCount == 2, "concurrent staging files=%d names=%v", tempCount, liveNames)
		c.Check(containsString(liveNames, "keep.txt"), "sentinel missing during concurrency: %v", liveNames)
		if sentinelBytes, err := os.ReadFile(dirIso + "/keep.txt"); err == nil {
			c.Check(bytes.Equal(sentinelBytes, sentinel), "sentinel content modified")
		} else {
			c.Check(false, "read sentinel: %v", err)
		}

		isoGate.releaseAll()
		c.Check(waitSignal(doneA, 5*time.Second) && waitSignal(doneB, 5*time.Second), "concurrent requests did not finish")

		c.Check(recA.Code == 200, "iso A code=%d body=%s", recA.Code, recA.Body.String())
		c.Check(recB.Code == 200, "iso B code=%d body=%s", recB.Code, recB.Body.String())
		c.Check(strings.Contains(recA.Body.String(), string(contentA)) && !strings.Contains(recA.Body.String(), string(contentB)),
			"request A cross-contaminated: %s", recA.Body.String())
		c.Check(strings.Contains(recB.Body.String(), string(contentB)) && !strings.Contains(recB.Body.String(), string(contentA)),
			"request B cross-contaminated: %s", recB.Body.String())
		c.Check(atomic.LoadInt32(&isoCalls) == 2, "iso calls=%d want 2", isoCalls)

		for i := 0; i < 2; i++ {
			u, ok := receiveUpload(isoUploads, 5*time.Second)
			c.Check(ok, "missing isolated upload %d", i)
			if u != nil {
				_, err := u.Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "isolated upload %d Open after return: %v", i, err)
			}
		}
		finalNames := dirEntryNames(t, dirIso)
		c.Check(len(finalNames) == 1 && finalNames[0] == "keep.txt", "TempDir must contain only the untouched sentinel, got %v", finalNames)

		// --- Two error levels over HTTP: a bad mapping is a 400 form error
		// with no resolver; a GraphQL validation error stays a 200 JSON
		// errors response and does not run resolvers.
		beforeEcho := atomic.LoadInt32(&echoCalls)

		badMapReq, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{
				"query":     `mutation Echo($cover: Upload, $copies: [Upload]) { uploadPairEcho(cover: $cover, copies: $copies) }`,
				"variables": map[string]interface{}{"file": nil},
			}),
			`{"f":["variables.missingKey"]}`,
			[]mpFile{{field: "f", filename: "x.bin", content: []byte("x")}}, false)
		badMapRec := httptest.NewRecorder()
		hHTTP.ServeHTTP(badMapRec, badMapReq)
		c.Check(badMapRec.Code == http.StatusBadRequest, "bad map HTTP status=%d body=%s", badMapRec.Code, badMapRec.Body.String())
		c.Check(!strings.Contains(badMapRec.Body.String(), `"errors"`), "bad map must be a form error, not GraphQL envelope: %s", badMapRec.Body.String())
		c.Check(atomic.LoadInt32(&echoCalls) == beforeEcho, "echo resolver ran for bad mapping")

		validationReq, _, _ := buildMultipartRequest(t, "/graphql",
			mustMarshalOperations(t, map[string]interface{}{
				"query":     "mutation UploadValidation { noSuchField }",
				"variables": map[string]interface{}{"file": nil},
			}),
			`{"f":["variables.file"]}`,
			[]mpFile{{field: "f", filename: "v.bin", content: []byte("v")}}, false)
		validationRec := httptest.NewRecorder()
		hHTTP.ServeHTTP(validationRec, validationReq)
		c.Check(validationRec.Code == http.StatusOK, "GraphQL validation error must keep 200: code=%d", validationRec.Code)
		c.Check(strings.Contains(validationRec.Body.String(), `"errors"`), "validation response lacks errors envelope: %s", validationRec.Body.String())
		c.Check(strings.Contains(validationRec.Body.String(), "noSuchField"), "validation message missing field name: %s", validationRec.Body.String())
		c.Check(atomic.LoadInt32(&echoCalls) == beforeEcho, "resolver ran despite GraphQL validation failure")
		c.Check(len(dirEntryNames(t, dirHTTP)) == 0, "dirHTTP leaked after error-level requests: %v", dirEntryNames(t, dirHTTP))

		// --- Feature disabled (Uploads == nil): multipart keeps the original
		// historical behavior (200 with GraphQL errors, no upload execution).
		hOff := handler.New(&handler.Config{Schema: echoSchema})
		offReq, _, _ := buildMultipartRequest(t, "/graphql", echoOps, echoMap,
			[]mpFile{{field: "f", filename: "echo.bin", contentType: "application/octet-stream", content: echoContent}}, false)
		offRec := httptest.NewRecorder()
		beforeOff := atomic.LoadInt32(&echoCalls)
		hOff.ServeHTTP(offRec, offReq)
		c.Check(offRec.Code == http.StatusOK, "disabled multipart status=%d body=%s", offRec.Code, offRec.Body.String())
		c.Check(strings.Contains(offRec.Body.String(), `"errors"`), "disabled multipart should retain historical GraphQL errors: %s", offRec.Body.String())
		c.Check(atomic.LoadInt32(&echoCalls) == beforeOff, "disabled multipart must not execute upload resolver")
	})
}

func containsString(xs []string, want string) bool {
	for _, x := range xs {
		if x == want {
			return true
		}
	}
	return false
}
