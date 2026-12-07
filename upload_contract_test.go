package handler_test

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
	"net/url"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
	"github.com/graphql-go/handler/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

type uploadTestCtxKey struct{}

func newUploadTempDir(t *testing.T) string {
	t.Helper()
	dir := t.TempDir()
	// A pre-existing file that belongs to the test, not to the handler;
	// cleanup must never remove anything it did not create.
	marker := filepath.Join(dir, "keep-me.txt")
	if err := os.WriteFile(marker, []byte("do-not-touch"), 0o644); err != nil {
		t.Fatalf("write marker: %v", err)
	}
	return dir
}

func listDir(t *testing.T, dir string) []string {
	t.Helper()
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("read temp dir %s: %v", dir, err)
	}
	names := make([]string, 0, len(entries))
	for _, entry := range entries {
		names = append(names, entry.Name())
	}
	return names
}

func mustSchema(t *testing.T, queryFields graphql.Fields, mutationFields graphql.Fields) graphql.Schema {
	t.Helper()
	if len(queryFields) == 0 {
		// GraphQL requires a Query root; mutation-only fixtures get a
		// harmless ping field.
		queryFields = graphql.Fields{
			"ping": &graphql.Field{
				Type: graphql.Int,
				Resolve: func(graphql.ResolveParams) (interface{}, error) {
					return 1, nil
				},
			},
		}
	}
	cfg := graphql.SchemaConfig{
		Query: graphql.NewObject(graphql.ObjectConfig{Name: "Query", Fields: queryFields}),
	}
	if mutationFields != nil {
		cfg.Mutation = graphql.NewObject(graphql.ObjectConfig{Name: "Mutation", Fields: mutationFields})
	}
	schema, err := graphql.NewSchema(cfg)
	if err != nil {
		t.Fatalf("build schema: %v", err)
	}
	return schema
}

func newUploadHandler(t *testing.T, schema *graphql.Schema, tempDir string, cb handler.ResultCallbackFn) *handler.Handler {
	t.Helper()
	cfg := &handler.Config{
		Schema:  schema,
		Uploads: &handler.UploadConfig{TempDir: tempDir},
		Pretty:  false,
	}
	if cb != nil {
		cfg.ResultCallbackFn = cb
	}
	return handler.New(cfg)
}

// mpBuilder builds real multipart/form-data bodies with multipart.Writer;
// part order follows call order so tests can put the file first.
type mpBuilder struct {
	buf bytes.Buffer
	w   *multipart.Writer
}

func newMP() *mpBuilder {
	m := &mpBuilder{}
	m.w = multipart.NewWriter(&m.buf)
	return m
}

func (m *mpBuilder) field(name, value string) {
	if err := m.w.WriteField(name, value); err != nil {
		panic(err)
	}
}

func (m *mpBuilder) jsonField(name string, value interface{}) {
	raw, err := json.Marshal(value)
	if err != nil {
		panic(err)
	}
	m.field(name, string(raw))
}

// filePart writes a file part with an explicit Content-Type header value
// (empty means no Content-Type header at all).
func (m *mpBuilder) filePart(fieldName, filename, contentType string, content []byte) {
	header := textproto.MIMEHeader{}
	header.Set("Content-Disposition", fmt.Sprintf(`form-data; name=%q; filename=%q`, fieldName, filename))
	if contentType != "" {
		header.Set("Content-Type", contentType)
	}
	part, err := m.w.CreatePart(header)
	if err != nil {
		panic(err)
	}
	if len(content) > 0 {
		if _, err := part.Write(content); err != nil {
			panic(err)
		}
	}
}

func (m *mpBuilder) close() {
	if err := m.w.Close(); err != nil {
		panic(err)
	}
}

func (m *mpBuilder) contentType() string { return m.w.FormDataContentType() }
func (m *mpBuilder) body() []byte        { return m.buf.Bytes() }

func operationsJSON(query string, variables interface{}) string {
	op := map[string]interface{}{"query": query}
	if variables != nil {
		op["variables"] = variables
	}
	raw, _ := json.Marshal(op)
	return string(raw)
}

func sendMP(h *handler.Handler, m *mpBuilder, target string) *httptest.ResponseRecorder {
	if target == "" {
		target = "/graphql"
	}
	req := httptest.NewRequest(http.MethodPost, target, bytes.NewReader(m.body()))
	req.Header.Set("Content-Type", m.contentType())
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func sendMPContext(h *handler.Handler, ctx context.Context, m *mpBuilder) *httptest.ResponseRecorder {
	req := httptest.NewRequestWithContext(ctx, http.MethodPost, "/graphql", bytes.NewReader(m.body()))
	req.Header.Set("Content-Type", m.contentType())
	rec := httptest.NewRecorder()
	h.ContextHandler(ctx, rec, req)
	return rec
}

func sendRawBody(h *handler.Handler, body []byte, contentType string) *httptest.ResponseRecorder {
	req := httptest.NewRequest(http.MethodPost, "/graphql", bytes.NewReader(body))
	req.Header.Set("Content-Type", contentType)
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func readUploadAll(c *taskcheck.C, up *handler.Upload) (string, error) {
	rc, err := up.Open()
	if err != nil {
		return "", err
	}
	defer rc.Close()
	data, err := io.ReadAll(rc)
	if err != nil {
		return string(data), err
	}
	return string(data), nil
}

// ---------------------------------------------------------------------------
// TestUploadAssociation: mapping semantics through the real engine
// ---------------------------------------------------------------------------

func TestUploadAssociation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Helper()

		// ---- Scenario 1: the exact contract example, file arrives first,
		// one file feeds two nested/list targets with independent cursors.
		dir1 := newUploadTempDir(t)
		payload1 := []byte("0123456789ABCDEF") // 16 bytes

		var attachCalls, urlProbeCalls int32
		var obs struct {
			cover           *handler.Upload
			copyOne         *handler.Upload
			copyZeroIsNull  bool
			samePointer     bool
			readersDistinct bool
			metaOK          bool
			prefixOK        bool
			cursorIsolated  bool
			fullRereadOK    bool
			openErr         error
		}

		assocSchema := mustSchema(t,
			graphql.Fields{
				"urlProbe": &graphql.Field{
					Type: graphql.String,
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&urlProbeCalls, 1)
						return "URL_PROBE_RAN", nil
					},
				},
			},
			graphql.Fields{
				"attach": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&attachCalls, 1)

						cover, _ := p.Args["cover"].(*handler.Upload)
						copies, _ := p.Args["copies"].([]interface{})
						obs.cover = cover
						if len(copies) == 2 {
							obs.copyZeroIsNull = copies[0] == nil
							obs.copyOne, _ = copies[1].(*handler.Upload)
						}
						obs.samePointer = cover != nil && cover == obs.copyOne
						if cover == nil {
							obs.openErr = errors.New("cover is not *Upload")
							return "ASSOC_OK", nil
						}

						obs.metaOK = cover.Filename == "report-<evil>.txt" &&
							cover.ContentType == "text/plain; charset=utf-8" &&
							cover.Size == int64(len(payload1))

						// Two cursors over the same Upload.
						readerA, errA := cover.Open()
						if errA != nil {
							obs.openErr = errA
							return "ASSOC_OK", nil
						}
						readerB, errB := obs.copyOne.Open()
						if errB != nil {
							obs.openErr = errB
							_ = readerA.Close()
							return "ASSOC_OK", nil
						}
						obs.readersDistinct = readerA != readerB

						prefixA := make([]byte, 4)
						nA, err := io.ReadFull(readerA, prefixA)
						obs.prefixOK = err == nil && nA == 4 && string(prefixA) == string(payload1[:4])

						prefixB := make([]byte, 4)
						if _, err := io.ReadFull(readerB, prefixB); err != nil {
							obs.openErr = err
						}

						// Closing cursor A must not touch cursor B.
						_ = readerA.Close()
						restB, err := io.ReadAll(readerB)
						_ = readerB.Close()
						obs.cursorIsolated = err == nil && string(append(prefixB, restB...)) == string(payload1)

						// A fresh Open always restarts at byte zero.
						fresh, err := cover.Open()
						if err != nil {
							obs.openErr = err
							return "ASSOC_OK", nil
						}
						all, err := io.ReadAll(fresh)
						_ = fresh.Close()
						obs.fullRereadOK = err == nil && string(all) == string(payload1)

						return "ASSOC_OK", nil
					},
				},
			})
		h1 := newUploadHandler(t, &assocSchema, dir1, nil)

		ops1 := operationsJSON(
			`mutation Attach($cover: Upload, $copies: [Upload]) { attach(cover: $cover, copies: $copies) }`,
			map[string]interface{}{
				"cover":  nil,
				"copies": []interface{}{nil, nil},
			})
		mp1 := newMP()
		// File part is written BEFORE operations/map to prove arbitrary order.
		mp1.filePart("f", "report-<evil>.txt", "text/plain; charset=utf-8", payload1)
		mp1.field("operations", ops1)
		mp1.field("map", `{"f":["variables.cover","variables.copies.1"]}`)
		mp1.close()

		target1 := "/graphql?query=" + url.QueryEscape(`{ urlProbe }`)
		rec1 := sendMP(h1, mp1, target1)
		body1 := rec1.Body.String()

		c.Check(rec1.Code == http.StatusOK, "canonical request status 200, got %d body=%s", rec1.Code, body1)
		c.Check(strings.Contains(body1, `"data"`), "canonical response carries data: %s", body1)
		c.Check(!strings.Contains(body1, `"errors"`), "canonical response has no GraphQL errors: %s", body1)
		c.Check(strings.Contains(body1, "ASSOC_OK"), "resolver result reached response: %s", body1)
		c.Check(atomic.LoadInt32(&attachCalls) == 1, "attach mutation called exactly once, got %d", attachCalls)
		c.Check(atomic.LoadInt32(&urlProbeCalls) == 0, "URL query must not bypass operations, urlProbe calls=%d", urlProbeCalls)

		c.Check(obs.openErr == nil, "resolver Open sequence succeeded: %v", obs.openErr)
		c.Check(obs.cover != nil && obs.copyOne != nil, "both mapped targets received *Upload")
		c.Check(obs.copyZeroIsNull, "unmapped list element remains JSON null")
		c.Check(obs.samePointer, "one file injects the same *Upload pointer at both targets")
		c.Check(obs.metaOK, "Filename/ContentType(verbatim)/Size metadata correct: fn=%q ct=%q size=%d",
			obs.cover.Filename, obs.cover.ContentType, obs.cover.Size)
		c.Check(obs.readersDistinct, "the two Open calls returned independent reader instances")
		c.Check(obs.prefixOK, "cursor prefix read returns original leading bytes")
		c.Check(obs.cursorIsolated, "closing one cursor leaves the other independent at its own offset with full content")
		c.Check(obs.fullRereadOK, "a fresh Open reads the whole file from the start")

		// ---- Scenario 2: nested input object + nested list coercion.
		dir2 := newUploadTempDir(t)
		payload2 := []byte("nested-input-payload-0123456789")
		var inputCalls int32
		var inputContent string
		var inputMeta handler.Upload
		inputType := graphql.NewInputObject(graphql.InputObjectConfig{
			Name: "AttachInput",
			Fields: graphql.InputObjectConfigFieldMap{
				"file":  &graphql.InputObjectFieldConfig{Type: handler.UploadType},
				"items": &graphql.InputObjectFieldConfig{Type: graphql.NewList(handler.UploadType)},
			},
		})
		inputSchema := mustSchema(t,
			graphql.Fields{"ping": &graphql.Field{Type: graphql.Int, Resolve: func(graphql.ResolveParams) (interface{}, error) {
				return 1, nil
			}}},
			graphql.Fields{
				"attachInput": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"input": &graphql.ArgumentConfig{Type: graphql.NewNonNull(inputType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&inputCalls, 1)
						in, _ := p.Args["input"].(map[string]interface{})
						fileUp, _ := in["file"].(*handler.Upload)
						items, _ := in["items"].([]interface{})
						itemUp, _ := items[0].(*handler.Upload)
						c.Check(fileUp != nil && itemUp == fileUp, "nested input/list coercion preserves the same *Upload")
						inputMeta = handler.Upload{Filename: fileUp.Filename, ContentType: fileUp.ContentType, Size: fileUp.Size}
						a, err := readUploadAll(c, fileUp)
						if err != nil {
							return nil, err
						}
						b, err := readUploadAll(c, itemUp)
						if err != nil {
							return nil, err
						}
						if a != b {
							return nil, errors.New("nested targets read different content")
						}
						inputContent = a
						return "INPUT_OK", nil
					},
				},
			})
		h2 := newUploadHandler(t, &inputSchema, dir2, nil)

		ops2 := operationsJSON(
			`mutation AttachInput($input: AttachInput!) { attachInput(input: $input) }`,
			map[string]interface{}{
				"input": map[string]interface{}{
					"file":  nil,
					"items": []interface{}{nil},
				},
			})
		mp2 := newMP()
		mp2.field("operations", ops2) // fields first this time
		mp2.field("map", `{"f":["variables.input.file","variables.input.items.0"]}`)
		mp2.filePart("f", "nested.bin", "application/octet-stream", payload2)
		mp2.close()
		rec2 := sendMP(h2, mp2, "")
		body2 := rec2.Body.String()
		c.Check(rec2.Code == 200 && strings.Contains(body2, "INPUT_OK"), "nested input scenario 200+INPUT_OK: %d %s", rec2.Code, body2)
		c.Check(atomic.LoadInt32(&inputCalls) == 1, "attachInput called once, got %d", inputCalls)
		c.Check(inputContent == string(payload2), "nested mapping content round-trips: %q", inputContent)
		c.Check(inputMeta.Size == int64(len(payload2)) && inputMeta.Filename == "nested.bin" &&
			inputMeta.ContentType == "application/octet-stream", "nested metadata: %+v", inputMeta)

		// ---- Scenario 3: two distinct files land in distinct variables.
		dir3 := newUploadTempDir(t)
		payloadA := []byte("AAAA-content")
		payloadB := []byte("BBBB-content-longer")
		var multiCalls int32
		var gotA, gotB string
		multiSchema := mustSchema(t, nil, graphql.Fields{
			"two": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"a": &graphql.ArgumentConfig{Type: handler.UploadType},
					"b": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&multiCalls, 1)
					ua, _ := p.Args["a"].(*handler.Upload)
					ub, _ := p.Args["b"].(*handler.Upload)
					var err error
					gotA, err = readUploadAll(c, ua)
					if err != nil {
						return nil, err
					}
					gotB, err = readUploadAll(c, ub)
					if err != nil {
						return nil, err
					}
					return "MULTI_OK", nil
				},
			},
		})
		h3 := newUploadHandler(t, &multiSchema, dir3, nil)
		mp3 := newMP()
		mp3.jsonField("operations", map[string]interface{}{
			"query":     `mutation Two($a: Upload, $b: Upload) { two(a: $a, b: $b) }`,
			"variables": map[string]interface{}{"a": nil, "b": nil},
		})
		mp3.field("map", `{"alpha":["variables.a"],"beta":["variables.b"]}`)
		mp3.filePart("alpha", "a.txt", "", payloadA) // no Content-Type header
		mp3.filePart("beta", "b.bin", "image/png", payloadB)
		mp3.close()
		rec3 := sendMP(h3, mp3, "")
		c.Check(rec3.Code == 200 && strings.Contains(rec3.Body.String(), "MULTI_OK"), "multi-file request ok: %d %s", rec3.Code, rec3.Body.String())
		c.Check(atomic.LoadInt32(&multiCalls) == 1, "two-file mutation called once")
		c.Check(gotA == string(payloadA) && gotB == string(payloadB), "distinct files keep distinct bytes: %q %q", gotA, gotB)

		// ---- Scenario 4: empty file is a valid upload with Size 0.
		dir4 := newUploadTempDir(t)
		var emptyCalls int32
		var emptySize int64
		var emptyReadLen int
		emptySchema := mustSchema(t, nil, graphql.Fields{
			"note": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"note": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&emptyCalls, 1)
					up, _ := p.Args["note"].(*handler.Upload)
					emptySize = up.Size
					data, err := readUploadAll(c, up)
					if err != nil {
						return nil, err
					}
					emptyReadLen = len(data)
					return "EMPTY_OK", nil
				},
			},
		})
		h4 := newUploadHandler(t, &emptySchema, dir4, nil)
		mp4 := newMP()
		mp4.jsonField("operations", map[string]interface{}{
			"query":     `mutation Note($note: Upload) { note(note: $note) }`,
			"variables": map[string]interface{}{"note": nil},
		})
		mp4.field("map", `{"f":["variables.note"]}`)
		mp4.filePart("f", "empty.dat", "application/octet-stream", []byte{})
		mp4.close()
		rec4 := sendMP(h4, mp4, "")
		c.Check(rec4.Code == 200 && strings.Contains(rec4.Body.String(), "EMPTY_OK"), "empty file request ok: %d %s", rec4.Code, rec4.Body.String())
		c.Check(atomic.LoadInt32(&emptyCalls) == 1, "empty-file mutation called once")
		c.Check(emptySize == 0 && emptyReadLen == 0, "empty upload reports Size 0 and reads zero bytes, got size=%d len=%d", emptySize, emptyReadLen)
	})
}

// ---------------------------------------------------------------------------
// TestUploadLifetime: callback visibility, cancellation interleaving,
// request isolation, panic cleanup and post-request invalidation.
// ---------------------------------------------------------------------------

func TestUploadLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Helper()

		// ---- L1: Uploads stay readable while ResultCallbackFn runs; after
		// Handler returns every handle is dead and only our files are gone.
		dir1 := newUploadTempDir(t)
		payload1 := []byte("callback-readable-payload-0123456789")
		var lifeCalls, callbackCalls int32
		var cbUpload *handler.Upload
		var cbReader io.ReadCloser

		lifeSchema := mustSchema(t,
			graphql.Fields{"ping": &graphql.Field{Type: graphql.Int, Resolve: func(graphql.ResolveParams) (interface{}, error) {
				return 1, nil
			}}},
			graphql.Fields{
				"life": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&lifeCalls, 1)
						up, _ := p.Args["file"].(*handler.Upload)
						data, err := readUploadAll(c, up)
						if err != nil {
							return nil, err
						}
						c.Check(data == string(payload1), "resolver reads full payload")
						return "LIFE_OK", nil
					},
				},
			})

		h1 := newUploadHandler(t, &lifeSchema, dir1, func(ctx context.Context, params *graphql.Params, result *graphql.Result, body []byte) {
			atomic.AddInt32(&callbackCalls, 1)
			c.Check(ctx != nil && params != nil && result != nil, "callback receives ctx/params/result")
			c.Check(len(body) > 0, "callback receives encoded response body (%d bytes)", len(body))
			c.Check(!result.HasErrors(), "callback sees a clean result")
			up, _ := params.VariableValues["file"].(*handler.Upload)
			c.Check(up != nil, "callback can reach the injected Upload via params.VariableValues")
			cbUpload = up
			rc, err := up.Open()
			c.Check(err == nil, "callback Open succeeds: %v", err)
			if err == nil {
				data, readErr := io.ReadAll(rc)
				c.Check(readErr == nil && string(data) == string(payload1), "callback reads original bytes from start")
				cbReader = rc // intentionally left open; Handler teardown must close it
			}
		})

		mp1 := newMP()
		mp1.jsonField("operations", map[string]interface{}{
			"query":     `mutation Life($file: Upload) { life(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		})
		mp1.field("map", `{"f":["variables.file"]}`)
		mp1.filePart("f", "life.bin", "application/octet-stream", payload1)
		mp1.close()
		rec1 := sendMP(h1, mp1, "")
		c.Check(rec1.Code == 200 && strings.Contains(rec1.Body.String(), "LIFE_OK"), "lifetime happy path: %d %s", rec1.Code, rec1.Body.String())
		c.Check(atomic.LoadInt32(&lifeCalls) == 1 && atomic.LoadInt32(&callbackCalls) == 1, "resolver and callback each ran once")

		if cbUpload != nil {
			_, err := cbUpload.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "post-return Open returns ErrUploadClosed, got %v", err)
		} else {
			c.Check(false, "callback never captured the Upload")
		}
		if cbReader != nil {
			n, err := cbReader.Read(make([]byte, 16))
			c.Check(errors.Is(err, handler.ErrUploadClosed), "post-return open reader Read returns ErrUploadClosed (n=%d): %v", n, err)
			c.Check(cbReader.Close() == nil, "Close after teardown is safe (1)")
			c.Check(cbReader.Close() == nil, "repeated Close is safe (2)")
		} else {
			c.Check(false, "callback did not leave a reader to inspect")
		}
		entries1 := listDir(t, dir1)
		c.Check(len(entries1) == 1 && entries1[0] == "keep-me.txt", "request temp file removed and marker untouched, entries=%v", entries1)

		// ---- L2: context cancellation while the resolver waits; concurrent
		// Open/Read racers must see either a valid operation or
		// ErrUploadClosed, never a usable handle after invalidation.
		dir2 := newUploadTempDir(t)
		payload2 := bytes.Repeat([]byte("cancel-race-"), 16) // 192 bytes
		entered := make(chan *handler.Upload, 1)
		resolverExited := make(chan struct{})
		var cancelCalls int32

		cancelSchema := mustSchema(t, nil, graphql.Fields{
			"wait": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&cancelCalls, 1)
					up, _ := p.Args["file"].(*handler.Upload)
					select {
					case entered <- up:
					default:
					}
					<-p.Context.Done()
					close(resolverExited)
					return nil, p.Context.Err()
				},
			},
		})
		h2 := newUploadHandler(t, &cancelSchema, dir2, nil)

		mp2 := newMP()
		mp2.jsonField("operations", map[string]interface{}{
			"query":     `mutation Wait($file: Upload) { wait(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		})
		mp2.field("map", `{"f":["variables.file"]}`)
		mp2.filePart("f", "cancel.bin", "", payload2)
		mp2.close()

		ctx2, cancel := context.WithCancel(context.Background())
		req2 := httptest.NewRequestWithContext(ctx2, http.MethodPost, "/graphql", bytes.NewReader(mp2.body()))
		req2.Header.Set("Content-Type", mp2.contentType())
		rec2 := httptest.NewRecorder()
		handlerDone := make(chan struct{})
		go func() {
			h2.ContextHandler(ctx2, rec2, req2)
			close(handlerDone)
		}()

		var up2 *handler.Upload
		select {
		case up2 = <-entered:
		case <-time.After(10 * time.Second):
			t.Fatal("cancel test: resolver never entered")
		}

		// One fully valid operation before cancellation.
		r1, err := up2.Open()
		c.Check(err == nil, "pre-cancel Open succeeds: %v", err)
		prefix := make([]byte, 16)
		n, err := io.ReadFull(r1, prefix)
		c.Check(err == nil && n == 16 && string(prefix) == string(payload2[:16]), "pre-cancel Read returns valid prefix")

		stopRacers := make(chan struct{})
		var racerWG sync.WaitGroup
		for i := 0; i < 4; i++ {
			racerWG.Add(1)
			go func(id int) {
				defer racerWG.Done()
				for {
					select {
					case <-stopRacers:
						return
					default:
					}
					rc, openErr := up2.Open()
					if openErr != nil {
						if !errors.Is(openErr, handler.ErrUploadClosed) {
							c.Check(false, "racer %d unexpected Open error: %v", id, openErr)
						}
						runtime.Gosched()
						continue
					}
					data, readErr := io.ReadAll(rc)
					_ = rc.Close()
					if readErr != nil {
						c.Check(errors.Is(readErr, handler.ErrUploadClosed), "racer %d Read error must be ErrUploadClosed: %v", id, readErr)
					} else {
						c.Check(string(data) == string(payload2), "racer %d read intact bytes before invalidation", id)
					}
				}
			}(i)
		}

		cancel()
		select {
		case <-handlerDone:
		case <-time.After(10 * time.Second):
			t.Fatal("cancel test: Handler did not return after context cancellation")
		}
		close(stopRacers)
		racerWG.Wait()
		select {
		case <-resolverExited:
		case <-time.After(10 * time.Second):
			t.Fatal("cancel test: blocked resolver was not unblocked by context cancellation")
		}

		_, openErr := up2.Open()
		c.Check(errors.Is(openErr, handler.ErrUploadClosed), "after cancellation Open returns ErrUploadClosed, got %v", openErr)
		_, readErr := r1.Read(make([]byte, 16))
		c.Check(errors.Is(readErr, handler.ErrUploadClosed), "after cancellation already-open reader Read returns ErrUploadClosed, got %v", readErr)
		c.Check(r1.Close() == nil && r1.Close() == nil, "canceled reader Close is idempotent")
		entries2 := listDir(t, dir2)
		c.Check(len(entries2) == 1 && entries2[0] == "keep-me.txt", "cancel request cleaned its temp file, entries=%v", entries2)
		c.Check(atomic.LoadInt32(&cancelCalls) == 1, "canceled resolver ran exactly once")
		c.Check(rec2.Code == http.StatusOK && strings.Contains(rec2.Body.String(), "context canceled"),
			"cancellation surfaces through the existing GraphQL error format (200), body=%s", rec2.Body.String())

		// ---- L3: two concurrent requests against one Handler and one
		// TempDir are isolated; while both resolvers are blocked the two
		// spool files coexist, and afterwards only the marker remains.
		dir3 := newUploadTempDir(t)
		payloadA := bytes.Repeat([]byte("AAAA-isolation-"), 32)
		payloadB := bytes.Repeat([]byte("BBBB-isolation-"), 32)
		type isoObs struct {
			up      *handler.Upload
			content string
		}
		ready := make(chan isoObs, 2)
		release := make(chan struct{})
		var isoCalls int32
		isoSchema := mustSchema(t, nil, graphql.Fields{
			"iso": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&isoCalls, 1)
					up, _ := p.Args["file"].(*handler.Upload)
					data, err := readUploadAll(c, up)
					if err != nil {
						return nil, err
					}
					ready <- isoObs{up: up, content: data}
					<-release
					return "ISO_OK", nil
				},
			},
		})
		h3 := newUploadHandler(t, &isoSchema, dir3, nil)

		buildIsoMP := func(payload []byte) *mpBuilder {
			m := newMP()
			m.jsonField("operations", map[string]interface{}{
				"query":     `mutation Iso($file: Upload) { iso(file: $file) }`,
				"variables": map[string]interface{}{"file": nil},
			})
			m.field("map", `{"f":["variables.file"]}`)
			m.filePart("f", "iso.bin", "application/octet-stream", payload)
			m.close()
			return m
		}

		var isoWG sync.WaitGroup
		recs := make([]*httptest.ResponseRecorder, 2)
		for i, payload := range [][]byte{payloadA, payloadB} {
			isoWG.Add(1)
			go func(i int, payload []byte) {
				defer isoWG.Done()
				recs[i] = sendMP(h3, buildIsoMP(payload), "")
			}(i, payload)
		}

		obsA := <-ready
		obsB := <-ready
		obsByContent := map[string]*handler.Upload{}
		c.Check(obsA.content == string(payloadA) || obsA.content == string(payloadB), "isolation: first request content is one of the payloads")
		c.Check(obsB.content == string(payloadA) || obsB.content == string(payloadB), "isolation: second request content is one of the payloads")
		c.Check(obsA.content != obsB.content, "concurrent requests did not cross streams: %q vs %q", obsA.content, obsB.content)
		obsByContent[obsA.content] = obsA.up
		obsByContent[obsB.content] = obsB.up
		c.Check(obsByContent[string(payloadA)].Size == int64(len(payloadA)), "request A metadata matches its own bytes")
		c.Check(obsByContent[string(payloadB)].Size == int64(len(payloadB)), "request B metadata matches its own bytes")

		inFlight := listDir(t, dir3)
		c.Check(len(inFlight) == 3, "two request temp files plus marker coexist in shared TempDir, entries=%v", inFlight)

		close(release)
		isoWG.Wait()
		for i, rec := range recs {
			c.Check(rec != nil && rec.Code == 200 && strings.Contains(rec.Body.String(), "ISO_OK"),
				"isolation request %d completed 200 ISO_OK: %v", i, rec)
		}
		c.Check(atomic.LoadInt32(&isoCalls) == 2, "both isolation resolvers ran")

		entries3 := listDir(t, dir3)
		c.Check(len(entries3) == 1 && entries3[0] == "keep-me.txt", "both requests reclaimed their temp files, entries=%v", entries3)
		for content, up := range obsByContent {
			_, err := up.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "isolation upload for %q invalid after return: %v", content, err)
		}

		// ---- L4: a panic in the callback still runs cleanup and propagates.
		dir4 := newUploadTempDir(t)
		var panicUp *handler.Upload
		panicSchema := mustSchema(t, nil, graphql.Fields{
			"panicUpload": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					panicUp, _ = p.Args["file"].(*handler.Upload)
					return "PANIC_SETUP_OK", nil
				},
			},
		})
		h4 := newUploadHandler(t, &panicSchema, dir4, func(context.Context, *graphql.Params, *graphql.Result, []byte) {
			panic("callback-boom")
		})
		mp4 := newMP()
		mp4.jsonField("operations", map[string]interface{}{
			"query":     `mutation P($file: Upload) { panicUpload(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		})
		mp4.field("map", `{"f":["variables.file"]}`)
		mp4.filePart("f", "p.bin", "", []byte("panic-cleanup"))
		mp4.close()

		panicked := false
		func() {
			defer func() {
				if r := recover(); r != nil {
					panicked = true
					c.Check(fmt.Sprint(r) == "callback-boom", "panic propagates unchanged, got %v", r)
				}
			}()
			req4 := httptest.NewRequest(http.MethodPost, "/graphql", bytes.NewReader(mp4.body()))
			req4.Header.Set("Content-Type", mp4.contentType())
			rec := httptest.NewRecorder()
			h4.ServeHTTP(rec, req4)
			c.Check(false, "expected callback panic to propagate")
		}()
		c.Check(panicked, "ServeHTTP panicked through the callback")
		if panicUp != nil {
			_, err := panicUp.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "panic unwind invalidated Upload: %v", err)
		}
		entries4 := listDir(t, dir4)
		c.Check(len(entries4) == 1 && entries4[0] == "keep-me.txt", "panic unwind removed temp file, entries=%v", entries4)
	})
}

// ---------------------------------------------------------------------------
// TestUploadHTTP: HTTP status contract, error levels, disabled mode and
// ordinary JSON/GET coexistence.
// ---------------------------------------------------------------------------

func TestUploadHTTP(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		t.Helper()

		dir := newUploadTempDir(t)
		var badAttachCalls, jsonPingCalls int32
		badSchema := mustSchema(t,
			graphql.Fields{
				"ping": &graphql.Field{Type: graphql.Int, Resolve: func(graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&jsonPingCalls, 1)
					return 7, nil
				}},
			},
			graphql.Fields{
				"attach": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&badAttachCalls, 1)
						return "SHOULD_NOT_RUN", nil
					},
				},
				"attachInt": &graphql.Field{
					Type: graphql.Int,
					Args: graphql.FieldConfigArgument{
						"n": &graphql.ArgumentConfig{Type: graphql.NewNonNull(graphql.Int)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&badAttachCalls, 1)
						return p.Args["n"].(int) + 1, nil
					},
				},
				"boom": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"file": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						atomic.AddInt32(&badAttachCalls, 1)
						up, _ := p.Args["file"].(*handler.Upload)
						if _, err := readUploadAll(c, up); err != nil {
							return nil, err
						}
						return nil, errors.New("resolver-boom")
					},
				},
			})
		h := newUploadHandler(t, &badSchema, dir, nil)

		goodOps := func(variables interface{}) string {
			return operationsJSON(`mutation Attach($file: Upload) { attach(file: $file) }`, variables)
		}
		goodVariables := func() map[string]interface{} { return map[string]interface{}{"file": nil} }

		// ---- H0: explicit ContextHandler with a custom context value.
		ctxDir := newUploadTempDir(t)
		var ctxCalls int32
		ctxSchema := mustSchema(t, nil, graphql.Fields{
			"ctxUpload": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: handler.UploadType},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&ctxCalls, 1)
					return "CTX:" + fmt.Sprint(p.Context.Value(uploadTestCtxKey{})), nil
				},
			},
		})
		hCtx := newUploadHandler(t, &ctxSchema, ctxDir, nil)
		ctx := context.WithValue(context.Background(), uploadTestCtxKey{}, "upload-ctx-42")
		mpCtx := newMP()
		mpCtx.jsonField("operations", map[string]interface{}{
			"query":     `mutation C($file: Upload) { ctxUpload(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		})
		mpCtx.field("map", `{"f":["variables.file"]}`)
		mpCtx.filePart("f", "ctx.bin", "", []byte("ctx"))
		mpCtx.close()
		recCtx := sendMPContext(hCtx, ctx, mpCtx)
		c.Check(recCtx.Code == 200 && strings.Contains(recCtx.Body.String(), "CTX:upload-ctx-42"),
			"ContextHandler upload path propagates explicit context: %d %s", recCtx.Code, recCtx.Body.String())
		c.Check(atomic.LoadInt32(&ctxCalls) == 1, "context upload resolver called once")

		// ---- H1: JSON and GET still work with Uploads enabled.
		jsonReq := httptest.NewRequest(http.MethodPost, "/graphql", strings.NewReader(`{"query":"{ ping }"}`))
		jsonReq.Header.Set("Content-Type", "application/json")
		jsonRec := httptest.NewRecorder()
		h.ServeHTTP(jsonRec, jsonReq)
		c.Check(jsonRec.Code == 200 && strings.Contains(jsonRec.Body.String(), `"ping":7`), "JSON route unaffected by Uploads config: %d %s", jsonRec.Code, jsonRec.Body.String())
		c.Check(atomic.LoadInt32(&jsonPingCalls) == 1, "JSON ping resolver ran")

		getReq := httptest.NewRequest(http.MethodGet, "/graphql?query=%7B%20ping%20%7D", nil)
		getRec := httptest.NewRecorder()
		h.ServeHTTP(getRec, getReq)
		c.Check(getRec.Code == 200 && strings.Contains(getRec.Body.String(), `"ping":7`), "GET route unaffected: %d %s", getRec.Code, getRec.Body.String())

		// ---- H2: every form/protocol/path defect is HTTP 400 and no
		// resolver is invoked.
		type badCase struct {
			name string
			body []byte
			ct   string
		}
		cases := make([]badCase, 0, 24)
		addMP := func(name string, m *mpBuilder) {
			m.close()
			cases = append(cases, badCase{name: name, body: m.body(), ct: m.contentType()})
		}
		rawCase := func(name, ct string, body []byte) {
			cases = append(cases, badCase{name: name, body: body, ct: ct})
		}

		// missing operations
		m := newMP()
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("missing_operations", m)

		// missing map
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("missing_map", m)

		// duplicate operations field
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("duplicate_operations", m)

		// duplicate map field
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":["variables.file"]}`)
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("duplicate_map", m)

		// duplicate file field name
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "first.txt", "", []byte("first"))
		m.filePart("f", "second.txt", "", []byte("second"))
		addMP("duplicate_file_field", m)

		// invalid operations JSON
		m = newMP()
		m.field("operations", "{not-json")
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("invalid_operations_json", m)

		// operations is JSON null / not an object
		m = newMP()
		m.field("operations", "null")
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("operations_null", m)

		// invalid map JSON
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", "{bad-map")
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("invalid_map_json", m)

		// map is a JSON array, not object
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `["variables.file"]`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("map_not_object", m)

		// map value is a string instead of path array
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":"variables.file"}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("map_value_not_array", m)

		// path not rooted at variables
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($file: Upload){ attach(file:$file) }`, map[string]interface{}{"file": nil}))
		m.field("map", `{"f":["query.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_no_variables_prefix", m)

		// missing object key (no intermediate creation)
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($file: Upload){ attach(file:$file) }`, map[string]interface{}{}))
		m.field("map", `{"f":["variables.missing"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_missing_key", m)

		// leading-zero array index
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($copies: [Upload]){ attach(file: $copies[0]) }`, map[string]interface{}{"copies": []interface{}{nil, nil}}))
		m.field("map", `{"f":["variables.copies.01"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_leading_zero_index", m)

		// index out of bounds
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($copies: [Upload]){ attach(file: $copies[0]) }`, map[string]interface{}{"copies": []interface{}{nil, nil}}))
		m.field("map", `{"f":["variables.copies.5"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_index_out_of_range", m)

		// negative index
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($copies: [Upload]){ attach(file: $copies[0]) }`, map[string]interface{}{"copies": []interface{}{nil, nil}}))
		m.field("map", `{"f":["variables.copies.-1"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_negative_index", m)

		// non-numeric index on array
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($copies: [Upload]){ attach(file: $copies[0]) }`, map[string]interface{}{"copies": []interface{}{nil, nil}}))
		m.field("map", `{"f":["variables.copies.x"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("path_non_numeric_index", m)

		// final target is an object, not null
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($file: Upload){ attach(file:$file) }`, map[string]interface{}{"file": map[string]interface{}{"x": 1}}))
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("target_not_null_object", m)

		// final target is a string, not null
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($file: Upload){ attach(file:$file) }`, map[string]interface{}{"file": "already-set"}))
		m.field("map", `{"f":["variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("target_not_null_string", m)

		// traversing through null to create an intermediate
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($file: Upload){ attach(file:$file) }`, map[string]interface{}{"a": nil}))
		m.field("map", `{"f":["variables.a.b"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("intermediate_null_traversal", m)

		// same target twice in one list
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":["variables.file","variables.file"]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("duplicate_target_same_list", m)

		// same target declared by two different files
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($a: Upload, $b: Upload){ attach(file:$a) }`, map[string]interface{}{"a": nil, "b": nil}))
		m.field("map", `{"f":["variables.a"],"g":["variables.a"]}`)
		m.filePart("f", "f.txt", "", []byte("f"))
		m.filePart("g", "g.txt", "", []byte("g"))
		addMP("duplicate_target_across_files", m)

		// map names a field with no file part
		m = newMP()
		m.field("operations", operationsJSON(`mutation Attach($x: Upload){ attach(file:$x) }`, map[string]interface{}{"x": nil}))
		m.field("map", `{"ghost":["variables.x"]}`)
		addMP("map_missing_file", m)

		// file present but map is empty / does not reference it
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("extra_file_unmapped", m)

		// empty reference list
		m = newMP()
		m.field("operations", goodOps(goodVariables()))
		m.field("map", `{"f":[]}`)
		m.filePart("f", "a.txt", "", []byte("x"))
		addMP("empty_path_list", m)

		// truncated body mid-stream
		full := newMP()
		full.field("operations", goodOps(goodVariables()))
		full.field("map", `{"f":["variables.file"]}`)
		full.filePart("f", "a.txt", "", bytes.Repeat([]byte("abcdefgh"), 64))
		full.close()
		rawCase("truncated_mid_body", full.contentType(), full.body()[:len(full.body())*3/5])

		// truncated MIME closing boundary
		rawCase("truncated_closing_boundary", full.contentType(), full.body()[:len(full.body())-12])

		// body is not multipart at all despite the content type
		rawCase("not_multipart_body", "multipart/form-data; boundary=zzz-boundary", []byte("this is not a multipart body"))

		// multipart content type without boundary parameter
		rawCase("missing_boundary", "multipart/form-data", full.body())

		for _, tc := range cases {
			rec := sendRawBody(h, tc.body, tc.ct)
			c.Check(rec.Code == http.StatusBadRequest, "case %s: expected 400, got %d body=%s", tc.name, rec.Code, truncateForLog(rec.Body.String()))
			c.Check(strings.Contains(rec.Header().Get("Content-Type"), "application/json"), "case %s: 400 error is JSON, ct=%q", tc.name, rec.Header().Get("Content-Type"))
		}
		c.Check(atomic.LoadInt32(&badAttachCalls) == 0, "no upload resolver may run for any 400 case, calls=%d", badAttachCalls)
		entriesAfterBad := listDir(t, dir)
		c.Check(len(entriesAfterBad) == 1 && entriesAfterBad[0] == "keep-me.txt", "400 cases cleaned all spool files, entries=%v", entriesAfterBad)

		// ---- H3: GraphQL-level failures keep the existing 200 + errors
		// response format and still clean up.
		// H3a: syntax error in the operations query.
		gqlDir1 := newUploadTempDir(t)
		var parseCalls int32
		parseSchema := mustSchema(t, nil, graphql.Fields{
			"attach": &graphql.Field{Type: graphql.String, Args: graphql.FieldConfigArgument{"file": &graphql.ArgumentConfig{Type: handler.UploadType}}, Resolve: func(graphql.ResolveParams) (interface{}, error) {
				atomic.AddInt32(&parseCalls, 1)
				return "OK", nil
			}},
		})
		hParse := newUploadHandler(t, &parseSchema, gqlDir1, nil)
		mParse := newMP()
		mParse.field("operations", `{"query":"mutation {{{ broken","variables":{"file":null}}`)
		mParse.field("map", `{"f":["variables.file"]}`)
		mParse.filePart("f", "a.txt", "", []byte("x"))
		mParse.close()
		recParse := sendMP(hParse, mParse, "")
		c.Check(recParse.Code == 200, "GraphQL parse error stays HTTP 200, got %d", recParse.Code)
		c.Check(strings.Contains(recParse.Body.String(), `"errors"`), "GraphQL parse error uses existing errors format: %s", recParse.Body.String())
		c.Check(atomic.LoadInt32(&parseCalls) == 0, "parse error runs no resolver")
		c.Check(listDir(t, gqlDir1)[0] == "keep-me.txt" && len(listDir(t, gqlDir1)) == 1, "parse-error request cleaned temp files")

		// H3b: variable type mismatch (Upload injected into Int!) is caught
		// by the untouched engine validation.
		mType := newMP()
		mType.jsonField("operations", map[string]interface{}{
			"query":     `mutation Bad($n: Int!) { attachInt(n: $n) }`,
			"variables": map[string]interface{}{"n": nil},
		})
		mType.field("map", `{"f":["variables.n"]}`)
		mType.filePart("f", "a.txt", "", []byte("not-an-int"))
		mType.close()
		recType := sendMP(h, mType, "")
		c.Check(recType.Code == 200, "variable validation error stays HTTP 200, got %d", recType.Code)
		c.Check(strings.Contains(recType.Body.String(), `"errors"`), "variable type error is a GraphQL error: %s", recType.Body.String())
		c.Check(atomic.LoadInt32(&badAttachCalls) == 0, "validation failure runs no resolver, calls=%d", badAttachCalls)
		c.Check(len(listDir(t, dir)) == 1, "validation-error request cleaned temp files, entries=%v", listDir(t, dir))

		// H3c: resolver returns an error after reading; existing format,
		// cleanup still happens.
		mBoom := newMP()
		mBoom.jsonField("operations", map[string]interface{}{
			"query":     `mutation Boom($file: Upload) { boom(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		})
		mBoom.field("map", `{"f":["variables.file"]}`)
		mBoom.filePart("f", "boom.txt", "", []byte("boom-bytes"))
		mBoom.close()
		recBoom := sendMP(h, mBoom, "")
		c.Check(recBoom.Code == 200, "resolver error stays HTTP 200, got %d", recBoom.Code)
		c.Check(strings.Contains(recBoom.Body.String(), "resolver-boom"), "resolver error message in GraphQL response: %s", recBoom.Body.String())
		c.Check(strings.Contains(recBoom.Body.String(), `"errors"`), "resolver error uses GraphQL errors format")
		c.Check(atomic.LoadInt32(&badAttachCalls) == 1, "boom resolver ran exactly once, calls=%d", badAttachCalls)
		c.Check(len(listDir(t, dir)) == 1, "resolver-error request cleaned temp files, entries=%v", listDir(t, dir))

		// ---- H4: feature disabled (Uploads == nil): multipart keeps the
		// historical unhandled behavior and NewRequestOptions is unchanged.
		var legacyCalls int32
		legacySchema := mustSchema(t,
			graphql.Fields{"plus": &graphql.Field{
				Type: graphql.Int,
				Args: graphql.FieldConfigArgument{"x": &graphql.ArgumentConfig{Type: graphql.NewNonNull(graphql.Int)}},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					atomic.AddInt32(&legacyCalls, 1)
					return p.Args["x"].(int) + 1, nil
				},
			}}, nil)
		legacyHandler := handler.New(&handler.Config{Schema: &legacySchema}) // no Uploads
		mLegacy := newMP()
		mLegacy.jsonField("operations", map[string]interface{}{
			"query":     `query P($x: Int!) { plus(x: $x) }`,
			"variables": map[string]interface{}{"x": 41, "file": nil},
		})
		mLegacy.field("map", `{"f":["variables.file"]}`)
		mLegacy.filePart("f", "legacy.txt", "", []byte("legacy"))
		mLegacy.close()

		// Direct old interface: multipart is not understood by NewRequestOptions.
		legacyReq := httptest.NewRequest(http.MethodPost, "/graphql", bytes.NewReader(mLegacy.body()))
		legacyReq.Header.Set("Content-Type", mLegacy.contentType())
		opts := handler.NewRequestOptions(legacyReq)
		c.Check(opts.Query == "" && opts.Variables == nil, "NewRequestOptions on multipart keeps historical empty result (Query=%q)", opts.Query)

		recLegacy := sendMP(legacyHandler, mLegacy, "")
		c.Check(recLegacy.Code == 200, "disabled handler multipart still returns 200 (historical behavior), got %d", recLegacy.Code)
		c.Check(strings.Contains(recLegacy.Body.String(), `"errors"`), "disabled multipart yields the existing GraphQL error response: %s", recLegacy.Body.String())
		c.Check(atomic.LoadInt32(&legacyCalls) == 0, "disabled multipart executes no resolver")

		// The same disabled handler still serves JSON normally.
		legacyJSON := httptest.NewRequest(http.MethodPost, "/graphql", strings.NewReader(`{"query":"query P($x:Int!){ plus(x:$x) }","variables":{"x":41}}`))
		legacyJSON.Header.Set("Content-Type", "application/json")
		legacyRec := httptest.NewRecorder()
		legacyHandler.ServeHTTP(legacyRec, legacyJSON)
		c.Check(legacyRec.Code == 200 && strings.Contains(legacyRec.Body.String(), `"plus":42`), "disabled handler JSON still works: %d %s", legacyRec.Code, legacyRec.Body.String())
		c.Check(atomic.LoadInt32(&legacyCalls) == 1, "legacy JSON resolver ran once")
	})
}

func truncateForLog(s string) string {
	if len(s) > 200 {
		return s[:200] + "..."
	}
	return s
}
