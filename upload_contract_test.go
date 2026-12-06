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
// Shared fixtures and helpers
// ---------------------------------------------------------------------------

const (
	ucQueryDirect = `mutation UcDirect($cover: Upload, $copies: [Upload]) {
		uploadDirect(cover: $cover, copies: $copies)
	}`
	ucQueryCoverOnly = `mutation UcCoverOnly($cover: Upload) { uploadDirect(cover: $cover) }`
	ucQueryNested    = `mutation UcNested($in: UploadInput) { uploadNested(input: $in) }`
	ucQueryBlock     = `mutation UcBlock($file: Upload!) { uploadBlock(file: $file) }`
	ucQueryError     = `mutation UcError($file: Upload!) { uploadError(file: $file) }`
	ucQueryPanic     = `mutation UcPanic($file: Upload!) { uploadPanic(file: $file) }`
	ucQueryPlus      = `query UcPlus($x: Int!) { plus(x: $x) }`
	ucQueryPing      = `{ ping }`
	ucQueryMarker    = `{ marker }`
)

type ucCtxKey struct{}

type ucReading struct {
	where       string
	data        []byte
	filename    string
	contentType string
	size        int64
}

type ucState struct {
	calls     int64
	plusCalls int64

	mu       sync.Mutex
	uploads  []*handler.Upload
	readings []ucReading

	entered chan struct{}
	release chan struct{}
}

func (s *ucState) addCall() int64   { return atomic.AddInt64(&s.calls, 1) }
func (s *ucState) addPlus() int64   { return atomic.AddInt64(&s.plusCalls, 1) }
func (s *ucState) callCount() int64 { return atomic.LoadInt64(&s.calls) }
func (s *ucState) plusCount() int64 { return atomic.LoadInt64(&s.plusCalls) }

func (s *ucState) record(where string, u *handler.Upload, data []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.uploads = append(s.uploads, u)
	s.readings = append(s.readings, ucReading{
		where:       where,
		data:        append([]byte(nil), data...),
		filename:    u.Filename,
		contentType: u.ContentType,
		size:        u.Size,
	})
}

func (s *ucState) capture(u *handler.Upload) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.uploads = append(s.uploads, u)
}

func (s *ucState) snapshot() ([]*handler.Upload, []ucReading) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return append([]*handler.Upload(nil), s.uploads...), append([]ucReading(nil), s.readings...)
}

func (s *ucState) lastUpload() *handler.Upload {
	s.mu.Lock()
	defer s.mu.Unlock()
	if len(s.uploads) == 0 {
		return nil
	}
	return s.uploads[len(s.uploads)-1]
}

func ucReadAll(u *handler.Upload) ([]byte, error) {
	rc, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	return io.ReadAll(rc)
}

func ucMustSchema(st *ucState, entered chan struct{}, release chan struct{}) *graphql.Schema {
	uploadType := handler.UploadType
	bundleInput := graphql.NewInputObject(graphql.InputObjectConfig{
		Name: "UploadInput",
		Fields: graphql.InputObjectConfigFieldMap{
			"cover":  &graphql.InputObjectFieldConfig{Type: uploadType},
			"copies": &graphql.InputObjectFieldConfig{Type: graphql.NewList(uploadType)},
		},
	})
	readAndRecord := func(where string, u *handler.Upload) (string, error) {
		data, err := ucReadAll(u)
		if err != nil {
			return "", err
		}
		st.record(where, u, data)
		return string(data), nil
	}

	mutation := graphql.NewObject(graphql.ObjectConfig{
		Name: "Mutation",
		Fields: graphql.Fields{
			"uploadDirect": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"cover":  &graphql.ArgumentConfig{Type: uploadType},
					"copies": &graphql.ArgumentConfig{Type: graphql.NewList(uploadType)},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					var parts []string
					if u, ok := p.Args["cover"].(*handler.Upload); ok && u != nil {
						s, err := readAndRecord("cover", u)
						if err != nil {
							return nil, err
						}
						parts = append(parts, "cover="+s)
					}
					if items, ok := p.Args["copies"].([]interface{}); ok {
						for i, item := range items {
							if u, ok := item.(*handler.Upload); ok && u != nil {
								s, err := readAndRecord(fmt.Sprintf("copies[%d]", i), u)
								if err != nil {
									return nil, err
								}
								parts = append(parts, fmt.Sprintf("copies%d=%s", i, s))
							}
						}
					}
					return strings.Join(parts, ";"), nil
				},
			},
			"uploadNested": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"input": &graphql.ArgumentConfig{Type: bundleInput},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					in, _ := p.Args["input"].(map[string]interface{})
					var parts []string
					if u, ok := in["cover"].(*handler.Upload); ok && u != nil {
						s, err := readAndRecord("input.cover", u)
						if err != nil {
							return nil, err
						}
						parts = append(parts, "cover="+s)
					}
					if items, ok := in["copies"].([]interface{}); ok {
						for i, item := range items {
							if u, ok := item.(*handler.Upload); ok && u != nil {
								s, err := readAndRecord(fmt.Sprintf("input.copies[%d]", i), u)
								if err != nil {
									return nil, err
								}
								parts = append(parts, fmt.Sprintf("copies%d=%s", i, s))
							}
						}
					}
					return strings.Join(parts, ";"), nil
				},
			},
			"uploadBlock": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: graphql.NewNonNull(uploadType)},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					u, _ := p.Args["file"].(*handler.Upload)
					st.capture(u)
					if entered != nil {
						entered <- struct{}{}
					}
					select {
					case <-p.Context.Done():
						return nil, p.Context.Err()
					case <-release:
						return "block-released", nil
					}
				},
			},
			"uploadError": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: graphql.NewNonNull(uploadType)},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					st.capture(p.Args["file"].(*handler.Upload))
					return nil, errors.New("uc-resolver-error-marker")
				},
			},
			"uploadPanic": &graphql.Field{
				Type: graphql.String,
				Args: graphql.FieldConfigArgument{
					"file": &graphql.ArgumentConfig{Type: graphql.NewNonNull(uploadType)},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					st.capture(p.Args["file"].(*handler.Upload))
					panic(errors.New("uc-resolver-panic-marker"))
				},
			},
		},
	})

	query := graphql.NewObject(graphql.ObjectConfig{
		Name: "Query",
		Fields: graphql.Fields{
			"ping": &graphql.Field{
				Type: graphql.String,
				Resolve: func(graphql.ResolveParams) (interface{}, error) {
					st.addCall()
					return "pong", nil
				},
			},
			"plus": &graphql.Field{
				Type: graphql.Int,
				Args: graphql.FieldConfigArgument{
					"x": &graphql.ArgumentConfig{Type: graphql.NewNonNull(graphql.Int)},
				},
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					st.addPlus()
					return p.Args["x"].(int) + 1, nil
				},
			},
			"marker": &graphql.Field{
				Type: graphql.String,
				Resolve: func(p graphql.ResolveParams) (interface{}, error) {
					return p.Context.Value(ucCtxKey{}).(string), nil
				},
			},
		},
	})

	schema, err := graphql.NewSchema(graphql.SchemaConfig{Query: query, Mutation: mutation})
	if err != nil {
		panic(fmt.Sprintf("uc schema build failed: %v", err))
	}
	return &schema
}

// ucMP is a tiny ordered multipart writer wrapper. Parts are emitted in the
// order calls are made, which lets tests place file parts before fields.
type ucMP struct {
	buf bytes.Buffer
	w   *multipart.Writer
	err error
}

func ucNewMP() *ucMP {
	m := &ucMP{}
	m.w = multipart.NewWriter(&m.buf)
	return m
}

func ucQuoteQuoted(s string) string {
	return "\"" + strings.NewReplacer(`\`, `\\`, `"`, `\"`).Replace(s) + "\""
}

func (m *ucMP) field(name, value string) *ucMP {
	if m.err == nil {
		m.err = m.w.WriteField(name, value)
	}
	return m
}

func (m *ucMP) file(name, filename, contentType string, content []byte) *ucMP {
	if m.err != nil {
		return m
	}
	h := textproto.MIMEHeader{}
	h.Set("Content-Disposition", fmt.Sprintf("form-data; name=%s; filename=%s", ucQuoteQuoted(name), ucQuoteQuoted(filename)))
	if contentType != "" {
		h.Set("Content-Type", contentType)
	}
	pw, err := m.w.CreatePart(h)
	if err != nil {
		m.err = err
		return m
	}
	if _, err := pw.Write(content); err != nil {
		m.err = err
	}
	return m
}

func (m *ucMP) close() *ucMP {
	if m.err == nil {
		m.err = m.w.Close()
	}
	return m
}

func (m *ucMP) bytes() []byte       { return m.buf.Bytes() }
func (m *ucMP) contentType() string { return m.w.FormDataContentType() }
func (m *ucMP) errOrNil() error     { return m.err }

func ucOpsJSON(query string, variables interface{}) string {
	b, err := json.Marshal(map[string]interface{}{
		"query":     query,
		"variables": variables,
	})
	if err != nil {
		panic(err)
	}
	return string(b)
}

func ucRequest(target, contentType string, body []byte) *http.Request {
	req := httptest.NewRequest(http.MethodPost, target, bytes.NewReader(body))
	if contentType != "" {
		req.Header.Set("Content-Type", contentType)
	}
	return req
}

func ucServe(h *handler.Handler, req *http.Request) *httptest.ResponseRecorder {
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func ucServeCtx(h *handler.Handler, ctx context.Context, req *http.Request) *httptest.ResponseRecorder {
	rec := httptest.NewRecorder()
	h.ContextHandler(ctx, rec, req)
	return rec
}

type ucHarness struct {
	t   *testing.T
	c   *taskcheck.C
	dir string
	st  *ucState
	h   *handler.Handler
}

func ucNewHarness(t *testing.T, c *taskcheck.C, cb handler.ResultCallbackFn) *ucHarness {
	dir := t.TempDir()
	st := &ucState{}
	schema := ucMustSchema(st, nil, nil)
	cfg := &handler.Config{
		Schema:  schema,
		Uploads: &handler.UploadConfig{TempDir: dir},
	}
	if cb != nil {
		cfg.ResultCallbackFn = cb
	}
	return &ucHarness{t: t, c: c, dir: dir, st: st, h: handler.New(cfg)}
}

func ucDecodeJSON(c *taskcheck.C, rec *httptest.ResponseRecorder) map[string]interface{} {
	var v map[string]interface{}
	if err := json.Unmarshal(rec.Body.Bytes(), &v); err != nil {
		c.Check(false, "response body is JSON: %v; body=%s", err, rec.Body.String())
		return nil
	}
	return v
}

func ucDirNames(c *taskcheck.C, dir string) []string {
	entries, err := os.ReadDir(dir)
	if err != nil {
		c.Check(false, "read temp dir %q: %v", dir, err)
		return nil
	}
	names := make([]string, 0, len(entries))
	for _, e := range entries {
		names = append(names, e.Name())
	}
	return names
}

func ucWaitSignal(c *taskcheck.C, ch <-chan struct{}, timeout time.Duration, what string) bool {
	select {
	case <-ch:
		return true
	case <-time.After(timeout):
		c.Check(false, "timed out waiting for %s", what)
		return false
	}
}

func ucGraphQLErrors(body string) bool {
	var v struct {
		Errors []json.RawMessage `json:"errors"`
	}
	return json.Unmarshal([]byte(body), &v) == nil && len(v.Errors) > 0
}

// ---------------------------------------------------------------------------
// TestUploadAssociation: parsing, correspondence and type wiring
// ---------------------------------------------------------------------------

func TestUploadAssociation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- A1: the prompt's exact shape, file part arriving first -------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte("assoc-dual-reference-payload-0001")
			ops := ucOpsJSON(ucQueryDirect, map[string]interface{}{
				"cover":  nil,
				"copies": []interface{}{nil, nil},
			})
			mp := ucNewMP().
				file("f", "sample.txt", "text/plain", payload). // file before operations/map
				field("operations", ops).
				field("map", `{"f":["variables.cover","variables.copies.1"]}`).
				close()
			c.Check(mp.errOrNil() == nil, "A1 build multipart: %v", mp.errOrNil())
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))

			c.Check(rec.Code == http.StatusOK, "A1 status 200, got %d body=%s", rec.Code, rec.Body.String())
			body := rec.Body.String()
			c.Check(strings.Contains(body, "assoc-dual-reference-payload-0001"), "A1 response echoes payload: %s", body)
			c.Check(ucGraphQLErrors(body) == false, "A1 has no GraphQL errors: %s", body)
			c.Check(fx.st.callCount() == 1, "A1 exactly one resolver call, got %d", fx.st.callCount())

			uploads, readings := fx.st.snapshot()
			c.Check(len(readings) == 2, "A1 two mapped references read, got %d", len(readings))
			if len(readings) == 2 {
				c.Check(readings[0].where == "cover" && bytes.Equal(readings[0].data, payload), "A1 cover reading: where=%s len=%d", readings[0].where, len(readings[0].data))
				c.Check(readings[1].where == "copies[1]" && bytes.Equal(readings[1].data, payload), "A1 copies[1] reading: where=%s len=%d", readings[1].where, len(readings[1].data))
				for _, r := range readings {
					c.Check(r.filename == "sample.txt", "A1 filename metadata=%q", r.filename)
					c.Check(r.contentType == "text/plain", "A1 content-type header preserved=%q", r.contentType)
					c.Check(r.size == int64(len(payload)), "A1 size=%d want %d", r.size, len(payload))
				}
			}
			c.Check(len(uploads) == 2 && uploads[0] == uploads[1], "A1 both positions share one *Upload instance")
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "A1 temp dir reclaimed after success")
			if len(uploads) == 2 {
				_, err := uploads[0].Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "A1 Upload dead after return: %v", err)
			}
		}

		// ---- A2: nested input object path, fields first, missing CT ------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte("nested-input-bundle-payload-0002-\xe2\x98\x83")
			ops := ucOpsJSON(ucQueryNested, map[string]interface{}{
				"in": map[string]interface{}{
					"cover":  nil,
					"copies": []interface{}{nil, nil},
				},
			})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.in.cover","variables.in.copies.1"]}`).
				file("f", "nested.bin", "", payload). // no Content-Type header on the part
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))

			c.Check(rec.Code == http.StatusOK, "A2 status 200, got %d body=%s", rec.Code, rec.Body.String())
			c.Check(strings.Contains(rec.Body.String(), "nested-input-bundle-payload-0002"), "A2 nested payload echoed: %s", rec.Body.String())
			c.Check(!ucGraphQLErrors(rec.Body.String()), "A2 no GraphQL errors: %s", rec.Body.String())
			c.Check(fx.st.callCount() == 1, "A2 one resolver call, got %d", fx.st.callCount())
			_, readings := fx.st.snapshot()
			c.Check(len(readings) == 2, "A2 two nested references, got %d", len(readings))
			if len(readings) == 2 {
				c.Check(readings[0].where == "input.cover" && bytes.Equal(readings[0].data, payload), "A2 input.cover bytes")
				c.Check(readings[1].where == "input.copies[1]" && bytes.Equal(readings[1].data, payload), "A2 input.copies[1] bytes")
				for _, r := range readings {
					c.Check(r.contentType == "", "A2 missing part Content-Type stays empty, got %q", r.contentType)
					c.Check(r.filename == "nested.bin" && r.size == int64(len(payload)), "A2 metadata filename/size")
				}
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "A2 temp dir reclaimed")
		}

		// ---- A3: empty file is readable and has size 0 ------------------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte{}
			ops := ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "empty.txt", "text/plain", payload).
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			c.Check(rec.Code == http.StatusOK, "A3 empty file status: %d %s", rec.Code, rec.Body.String())
			c.Check(!ucGraphQLErrors(rec.Body.String()), "A3 no errors: %s", rec.Body.String())
			_, readings := fx.st.snapshot()
			c.Check(len(readings) == 1 && len(readings[0].data) == 0 && readings[0].size == 0, "A3 empty reading/size, got %+v", readings)
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "A3 temp dir reclaimed")
		}

		// ---- A4: URL query parameters cannot bypass operations -----------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte("url-query-cannot-bypass-0004")
			ops := ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "u.txt", "text/plain", payload).
				close()
			target := "/graphql?query=" + url.QueryEscape(`{ plus(x: 41) }`) + "&variables=" + url.QueryEscape(`{"x":41}`)
			rec := ucServe(fx.h, ucRequest(target, mp.contentType(), mp.bytes()))
			body := rec.Body.String()
			c.Check(rec.Code == http.StatusOK, "A4 status: %d %s", rec.Code, body)
			c.Check(strings.Contains(body, "url-query-cannot-bypass-0004"), "A4 operations payload executed: %s", body)
			c.Check(!strings.Contains(body, `"plus":42`), "A4 URL query was not executed: %s", body)
			c.Check(fx.st.plusCount() == 0, "A4 plus resolver never called from URL, got %d", fx.st.plusCount())
			c.Check(fx.st.callCount() == 1, "A4 only the operations mutation ran: %d", fx.st.callCount())
		}

		// ---- A5: protocol / mapping failures all -> 400, no resolver ----
		validOps := func(query string, variables interface{}) string { return ucOpsJSON(query, variables) }
		badCases := []struct {
			name string
			mp   func() *ucMP
			cut  int
		}{
			{"path-not-rooted-at-variables", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"missing-object-key", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{})).
					field("map", `{"f":["variables.missing"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"array-index-leading-zero", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryDirect, map[string]interface{}{"copies": []interface{}{nil, nil}})).
					field("map", `{"f":["variables.copies.01"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"array-index-out-of-bounds", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryDirect, map[string]interface{}{"copies": []interface{}{nil}})).
					field("map", `{"f":["variables.copies.2"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"array-index-negative", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryDirect, map[string]interface{}{"copies": []interface{}{nil}})).
					field("map", `{"f":["variables.copies.-1"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"array-index-non-numeric", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryDirect, map[string]interface{}{"copies": []interface{}{nil}})).
					field("map", `{"f":["variables.copies.foo"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"target-not-null-string", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": "already"})).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"descend-through-null", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover.x"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"empty-path-segment", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover."]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"duplicate-target-within-list", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover","variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"duplicate-target-across-files", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"],"g":["variables.cover"]}`).
					file("f", "a.txt", "text/plain", []byte("a")).file("g", "b.txt", "text/plain", []byte("b")).close()
			}, 0},
			{"map-references-missing-file", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"ghost":["variables.cover"]}`).close()
			}, 0},
			{"empty-map", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"extra-file-without-map-entry", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).
					file("f", "a.txt", "text/plain", []byte("a")).file("extra", "e.txt", "text/plain", []byte("e")).close()
			}, 0},
			{"empty-reference-list", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":[]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"map-value-not-array", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":"variables.cover"}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"invalid-map-json", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{not-json`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"invalid-operations-json", func() *ucMP {
				return ucNewMP().field("operations", `{not-json`).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"operations-not-object", func() *ucMP {
				return ucNewMP().field("operations", `[1,2,3]`).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"duplicate-operations-field", func() *ucMP {
				return ucNewMP().
					field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"duplicate-map-field", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).
					field("map", `{"f":["variables.cover"]}`).
					file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"duplicate-file-field", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).
					file("f", "a.txt", "text/plain", []byte("a")).
					file("f", "b.txt", "text/plain", []byte("bb")).close()
			}, 0},
			{"unexpected-text-field", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).field("bonus", "ignored").
					file("f", "a.txt", "text/plain", []byte("x")).close()
			}, 0},
			{"truncated-tail-1", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", []byte("truncation-payload")).close()
			}, 1},
			{"truncated-tail-mid", func() *ucMP {
				return ucNewMP().field("operations", validOps(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
					field("map", `{"f":["variables.cover"]}`).file("f", "a.txt", "text/plain", bytes.Repeat([]byte("abcdefgh"), 64)).close()
			}, 48},
			{"garbage-multipart-body", func() *ucMP {
				return ucNewMP() // replaced below
			}, -1},
		}

		for _, tc := range badCases {
			fx := ucNewHarness(t, c, nil)
			var body []byte
			ct := "multipart/form-data; boundary=uc-boundary"
			if tc.name == "garbage-multipart-body" {
				body = []byte("this is not a multipart document at all")
			} else {
				mp := tc.mp()
				c.Check(mp.errOrNil() == nil, "[%s] build: %v", tc.name, mp.errOrNil())
				body = mp.bytes()
				ct = mp.contentType()
				if tc.cut > 0 && tc.cut < len(body) {
					body = body[:len(body)-tc.cut]
				}
			}
			rec := ucServe(fx.h, ucRequest("/graphql", ct, body))
			c.Check(rec.Code == http.StatusBadRequest, "[%s] want 400, got %d body=%s", tc.name, rec.Code, rec.Body.String())
			c.Check(fx.st.callCount() == 0, "[%s] no resolver may run, calls=%d", tc.name, fx.st.callCount())
			c.Check(strings.Contains(rec.Body.String(), `"errors"`), "[%s] 400 carries error JSON: %s", tc.name, rec.Body.String())
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "[%s] all spooled temp files removed", tc.name)
		}

		// ---- A6: GraphQL's own error layer stays HTTP 200 + errors -------
		{
			// Variable type mismatch: *Upload placed where Int! is expected;
			// the untouched engine must reject it through normal validation.
			fx := ucNewHarness(t, c, nil)
			ops := ucOpsJSON(ucQueryPlus, map[string]interface{}{"x": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.x"]}`).
				file("f", "not-int.txt", "text/plain", []byte("x")).close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			body := rec.Body.String()
			c.Check(rec.Code == http.StatusOK, "A6 type mismatch keeps GraphQL HTTP status 200, got %d", rec.Code)
			c.Check(ucGraphQLErrors(body), "A6 type mismatch uses GraphQL errors format: %s", body)
			c.Check(strings.Contains(body, "Int"), "A6 error mentions expected Int: %s", body)
			c.Check(fx.st.plusCount() == 0 && fx.st.callCount() == 0, "A6 no resolver executed")
		}
		{
			// Query validation error (unknown field) with a valid upload mapping.
			fx := ucNewHarness(t, c, nil)
			q := `mutation UcBadField($f: Upload) { noSuchUploadField(file: $f) }`
			ops := ucOpsJSON(q, map[string]interface{}{"f": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.f"]}`).
				file("f", "a.txt", "text/plain", []byte("x")).close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			c.Check(rec.Code == http.StatusOK, "A6 validation error status 200, got %d", rec.Code)
			c.Check(ucGraphQLErrors(rec.Body.String()), "A6 validation errors in GraphQL format: %s", rec.Body.String())
			c.Check(fx.st.callCount() == 0, "A6 validation blocks all resolvers")
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "A6 cleanup after validation error")
		}
	})
}

// ---------------------------------------------------------------------------
// TestUploadLifetime: callback visibility, cursors, cancellation, cleanup
// ---------------------------------------------------------------------------

type ucOutcome struct {
	data []byte
	err  error
}

func TestUploadLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- L1: readable inside ResultCallbackFn; independent cursors ----
		{
			payload := []byte("lifetime-callback-dual-cursor-payload-0001")
			var callbackRan int32
			var fx *ucHarness
			fx = ucNewHarness(t, c, func(ctx context.Context, params *graphql.Params, result *graphql.Result, body []byte) {
				atomic.StoreInt32(&callbackRan, 1)
				c.Check(len(result.Errors) == 0, "L1 callback: no GraphQL errors: %v", result.Errors)
				c.Check(len(body) > 0 && bytes.Contains(body, payload), "L1 callback received encoded body with payload")
				uploads, _ := fx.st.snapshot()
				c.Check(len(uploads) == 2 && uploads[0] == uploads[1], "L1 callback sees one shared Upload at two refs")
				if len(uploads) < 2 {
					return
				}
				uA, uB := uploads[0], uploads[1]

				rA, err := uA.Open()
				c.Check(err == nil, "L1 Open cursor A: %v", err)
				rB, err := uB.Open()
				c.Check(err == nil, "L1 Open cursor B: %v", err)

				head := make([]byte, 5)
				n, err := io.ReadFull(rA, head)
				c.Check(err == nil && n == 5 && string(head) == string(payload[:5]), "L1 cursor A prefix read")

				c.Check(rA.Close() == nil, "L1 close reader A")
				c.Check(rA.Close() == nil, "L1 repeated Close A is safe")
				_, err = rA.Read(make([]byte, 8))
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L1 Read on closed A returns ErrUploadClosed: %v", err)

				allB, err := io.ReadAll(rB)
				c.Check(err == nil && bytes.Equal(allB, payload), "L1 cursor B reads full bytes from start despite A close")
				c.Check(rB.Close() == nil, "L1 close reader B")

				names := ucDirNames(c, fx.dir)
				c.Check(len(names) == 1, "L1 exactly one spool file visible during callback, got %v", names)
				if len(names) == 1 {
					c.Check(strings.HasPrefix(names[0], "graphql-upload-"), "L1 server-generated random name: %s", names[0])
					c.Check(!strings.Contains(names[0], "callback.txt"), "L1 client filename not used in path: %s", names[0])
				}
			})
			ops := ucOpsJSON(ucQueryDirect, map[string]interface{}{
				"cover":  nil,
				"copies": []interface{}{nil, nil},
			})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover","variables.copies.1"]}`).
				file("f", "callback.txt", "text/plain; charset=utf-8", payload).
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))

			c.Check(rec.Code == http.StatusOK, "L1 status: %d %s", rec.Code, rec.Body.String())
			c.Check(atomic.LoadInt32(&callbackRan) == 1, "L1 ResultCallbackFn ran")
			uploads, readings := fx.st.snapshot()
			c.Check(len(readings) == 2, "L1 resolver read both references")
			for _, r := range readings {
				c.Check(r.filename == "callback.txt", "L1 filename metadata")
				c.Check(r.contentType == "text/plain; charset=utf-8", "L1 raw content-type metadata: %q", r.contentType)
				c.Check(r.size == int64(len(payload)), "L1 size metadata")
			}
			if len(uploads) > 0 {
				_, err := uploads[0].Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L1 Upload invalid after Handler return: %v", err)
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "L1 temp files removed after return: %v", ucDirNames(c, fx.dir))
		}

		// ---- L2: resolver error response still triggers cleanup ----------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte("resolver-error-payload")
			ops := ucOpsJSON(ucQueryError, map[string]interface{}{"file": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.file"]}`).
				file("f", "err.txt", "text/plain", payload).
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			body := rec.Body.String()
			c.Check(rec.Code == http.StatusOK, "L2 resolver error stays HTTP 200: %d", rec.Code)
			c.Check(strings.Contains(body, "uc-resolver-error-marker"), "L2 GraphQL error body preserves resolver message: %s", body)
			c.Check(ucGraphQLErrors(body), "L2 standard GraphQL errors format")
			c.Check(fx.st.callCount() == 1, "L2 resolver ran once")
			u := fx.st.lastUpload()
			c.Check(u != nil, "L2 upload captured")
			if u != nil {
				_, err := u.Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L2 upload dead after resolver error: %v", err)
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "L2 temp cleaned after resolver error")
		}

		// ---- L2b: resolver panic is converted by the engine; cleanup runs -
		{
			fx := ucNewHarness(t, c, nil)
			ops := ucOpsJSON(ucQueryPanic, map[string]interface{}{"file": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.file"]}`).
				file("f", "panic-resolver.txt", "text/plain", []byte("resolver-panic-payload")).
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			body := rec.Body.String()
			c.Check(rec.Code == http.StatusOK, "L2b resolver panic stays GraphQL HTTP 200, got %d", rec.Code)
			c.Check(strings.Contains(body, "uc-resolver-panic-marker"), "L2b panic converted to GraphQL error: %s", body)
			c.Check(ucGraphQLErrors(body), "L2b standard GraphQL errors format")
			c.Check(fx.st.callCount() == 1, "L2b resolver ran once")
			u := fx.st.lastUpload()
			if u != nil {
				_, err := u.Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L2b upload invalid after resolver panic: %v", err)
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "L2b temp cleaned after resolver panic")
		}

		// ---- L3: panic inside the callback propagates and cleans up -------
		{
			fx := ucNewHarness(t, c, func(context.Context, *graphql.Params, *graphql.Result, []byte) {
				panic(errors.New("uc-callback-panic-marker"))
			})
			payload := []byte("callback-panic-payload")
			ops := ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "panic.txt", "text/plain", payload).
				close()
			req := ucRequest("/graphql", mp.contentType(), mp.bytes())
			rec := httptest.NewRecorder()

			panicCh := make(chan interface{}, 1)
			go func() {
				defer func() { panicCh <- recover() }()
				fx.h.ServeHTTP(rec, req)
			}()
			select {
			case recovered := <-panicCh:
				c.Check(recovered != nil, "L3 callback panic propagates through ServeHTTP")
				msg := fmt.Sprint(recovered)
				c.Check(strings.Contains(msg, "uc-callback-panic-marker"), "L3 panic identity/message: %s", msg)
			case <-time.After(10 * time.Second):
				c.Check(false, "L3 handler did not return after callback panic")
			}
			uploads, _ := fx.st.snapshot()
			c.Check(len(uploads) == 1, "L3 resolver completed before callback panic")
			if len(uploads) == 1 {
				_, err := uploads[0].Open()
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L3 upload invalid after panic unwind: %v", err)
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "L3 temp files removed during panic unwind")
		}

		// ---- L4: context cancellation interleaved with Open/Read ----------
		{
			entered := make(chan struct{})
			release := make(chan struct{})
			st4 := &ucState{}
			schema4 := ucMustSchema(st4, entered, release)
			dir4 := t.TempDir()
			h4 := handler.New(&handler.Config{
				Schema:  schema4,
				Uploads: &handler.UploadConfig{TempDir: dir4},
			})
			payload4 := bytes.Repeat([]byte("cancel-interleave-payload-"), 32)
			ops := ucOpsJSON(ucQueryBlock, map[string]interface{}{"file": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.file"]}`).
				file("f", "block.bin", "application/octet-stream", payload4).
				close()
			req4 := ucRequest("/graphql", mp.contentType(), mp.bytes())

			ctx4, cancel4 := context.WithCancel(context.Background())
			rec4 := httptest.NewRecorder()
			done4 := make(chan struct{})
			go func() {
				h4.ContextHandler(ctx4, rec4, req4)
				close(done4)
			}()

			if !ucWaitSignal(c, entered, 10*time.Second, "block resolver entered") {
				cancel4()
				close(release)
				return
			}
			u4 := st4.lastUpload()
			c.Check(u4 != nil, "L4 upload captured by blocked resolver")

			// One fully valid operation before invalidation, plus a held reader.
			preR, err := u4.Open()
			c.Check(err == nil, "L4 pre-cancel Open: %v", err)
			preData, err := io.ReadAll(preR)
			c.Check(err == nil && bytes.Equal(preData, payload4), "L4 pre-cancel read is the full payload")
			c.Check(preR.Close() == nil, "L4 pre reader close")

			heldR, err := u4.Open()
			c.Check(err == nil, "L4 held reader Open: %v", err)

			var hammerWG sync.WaitGroup
			var outcomeMu sync.Mutex
			outcomes := make([]ucOutcome, 0, 1024)
			var stopHammer int32
			var validHammerReads int64
			hot := make(chan struct{}, 1)
			for g := 0; g < 8; g++ {
				hammerWG.Add(1)
				go func() {
					defer hammerWG.Done()
					for atomic.LoadInt32(&stopHammer) == 0 {
						rc, openErr := u4.Open()
						if openErr != nil {
							outcomeMu.Lock()
							outcomes = append(outcomes, ucOutcome{err: openErr})
							outcomeMu.Unlock()
							continue
						}
						data, readErr := io.ReadAll(rc)
						_ = rc.Close()
						outcomeMu.Lock()
						outcomes = append(outcomes, ucOutcome{data: data, err: readErr})
						outcomeMu.Unlock()
						if readErr == nil && bytes.Equal(data, payload4) {
							atomic.AddInt64(&validHammerReads, 1)
							select {
							case hot <- struct{}{}:
							default:
							}
						}
					}
				}()
			}

			c.Check(ucWaitSignal(c, hot, 10*time.Second, "hammer completed a valid read"), "L4 hammer observed a live upload")
			cancel4()

			if !ucWaitSignal(c, done4, 10*time.Second, "ContextHandler return after cancellation") {
				atomic.StoreInt32(&stopHammer, 1)
				hammerWG.Wait()
				close(release)
				return
			}
			atomic.StoreInt32(&stopHammer, 1)
			hammerWG.Wait()
			close(release)

			c.Check(strings.Contains(rec4.Body.String(), "context canceled"), "L4 cancellation surfaces as GraphQL error body: %s", rec4.Body.String())

			// The held reader must be invalidated by cancellation/cleanup.
			_, err = heldR.Read(make([]byte, 1))
			c.Check(errors.Is(err, handler.ErrUploadClosed), "L4 held reader Read after cancel -> ErrUploadClosed: %v", err)
			c.Check(heldR.Close() == nil, "L4 held reader Close safe")
			c.Check(heldR.Close() == nil, "L4 held reader double Close safe")

			_, err = u4.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "L4 Open after cancellation/return -> ErrUploadClosed: %v", err)
			c.Check(len(ucDirNames(c, dir4)) == 0, "L4 temp dir reclaimed after cancellation")

			outcomeMu.Lock()
			got := append([]ucOutcome(nil), outcomes...)
			outcomeMu.Unlock()
			c.Check(len(got) > 0, "L4 hammer produced outcomes")
			bad := 0
			for _, o := range got {
				switch {
				case o.err != nil && errors.Is(o.err, handler.ErrUploadClosed):
					// acceptable interleaving outcome
				case o.err == nil && bytes.Equal(o.data, payload4):
					// a complete valid operation before invalidation
				default:
					bad++
					c.Check(false, "L4 hammer outcome violates contract: err=%v dataLen=%d", o.err, len(o.data))
				}
			}
			c.Check(bad == 0, "L4 every interleaved Open/Read either completed validly or returned ErrUploadClosed")
			c.Check(atomic.LoadInt64(&validHammerReads) > 0, "L4 concurrent valid reads happened before invalidation")
		}

		// ---- L5: cancelling while the request body is still streaming ----
		{
			fx := ucNewHarness(t, c, nil)
			pr, pw := io.Pipe() // pr is the request body (reader); pw feeds the multipart writer
			mw := multipart.NewWriter(pw)
			ct := mw.FormDataContentType()

			firstChunk := make(chan struct{})
			writerDone := make(chan struct{})
			releaseWriter := make(chan struct{})
			go func() {
				defer close(writerDone)
				_ = mw.WriteField("operations", ucOpsJSON(ucQueryBlock, map[string]interface{}{"file": nil}))
				_ = mw.WriteField("map", `{"f":["variables.file"]}`)
				hdr := textproto.MIMEHeader{}
				hdr.Set("Content-Disposition", `form-data; name="f"; filename="slow.bin"`)
				fw, err := mw.CreatePart(hdr)
				if err != nil {
					return
				}
				if _, err := fw.Write([]byte("partial-bytes")); err != nil {
					return
				}
				close(firstChunk)
				<-releaseWriter
				_, _ = fw.Write(bytes.Repeat([]byte("z"), 4096))
				_ = mw.Close()
			}()

			req := &http.Request{
				Method: http.MethodPost,
				URL:    mustParseURL("/graphql"),
				Header: http.Header{},
				Body:   pr,
			}
			req.Header.Set("Content-Type", ct)

			ctx5, cancel5 := context.WithCancel(context.Background())
			rec5 := httptest.NewRecorder()
			done5 := make(chan struct{})
			go func() {
				fx.h.ContextHandler(ctx5, rec5, req)
				close(done5)
			}()

			if !ucWaitSignal(c, firstChunk, 10*time.Second, "slow writer reached file body") {
				cancel5()
				close(releaseWriter)
				return
			}
			cancel5()
			if !ucWaitSignal(c, done5, 10*time.Second, "streaming handler unblocked after cancel") {
				close(releaseWriter)
				return
			}
			c.Check(rec5.Code == http.StatusBadRequest, "L5 aborted stream -> 400, got %d body=%s", rec5.Code, rec5.Body.String())
			c.Check(fx.st.callCount() == 0, "L5 no resolver ran")
			close(releaseWriter)
			ucWaitSignal(c, writerDone, 5*time.Second, "pipe writer goroutine exited")
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "L5 partial spool removed after abort")
		}
	})
}

func mustParseURL(s string) *url.URL {
	u, err := url.Parse(s)
	if err != nil {
		panic(err)
	}
	return u
}

// ---------------------------------------------------------------------------
// TestUploadHTTP: production HTTP entry points, isolation and compatibility
// ---------------------------------------------------------------------------

func TestUploadHTTP(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- H1: ServeHTTP drives the full multipart upload path ----------
		{
			fx := ucNewHarness(t, c, nil)
			payload := []byte("http-serve-http-payload-0001")
			ops := ucOpsJSON(ucQueryDirect, map[string]interface{}{
				"cover":  nil,
				"copies": []interface{}{nil, nil},
			})
			mp := ucNewMP().
				file("f", "http.txt", "text/plain", payload).
				field("operations", ops).
				field("map", `{"f":["variables.cover","variables.copies.1"]}`).
				close()
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			c.Check(rec.Code == http.StatusOK, "H1 ServeHTTP status: %d %s", rec.Code, rec.Body.String())
			c.Check(strings.HasPrefix(rec.Header().Get("Content-Type"), "application/json"), "H1 JSON content type: %q", rec.Header().Get("Content-Type"))
			decoded := ucDecodeJSON(c, rec)
			c.Check(decoded != nil, "H1 response decoded")
			if decoded != nil {
				_, hasData := decoded["data"]
				c.Check(hasData, "H1 response has data")
				c.Check(!ucGraphQLErrors(rec.Body.String()), "H1 no errors: %s", rec.Body.String())
			}
			c.Check(fx.st.callCount() == 1, "H1 one resolver call")
			_, readings := fx.st.snapshot()
			c.Check(len(readings) == 2 && bytes.Equal(readings[0].data, payload) && bytes.Equal(readings[1].data, payload), "H1 both refs read payload")
		}

		// ---- H2: explicit ContextHandler carries the caller context -------
		{
			const ctxValue = "uc-explicit-context-7"
			fx := ucNewHarness(t, c, func(ctx context.Context, _ *graphql.Params, result *graphql.Result, _ []byte) {
				c.Check(ctx.Value(ucCtxKey{}) == ctxValue, "H2 callback sees explicit context value")
				c.Check(len(result.Errors) == 0, "H2 callback result clean: %v", result.Errors)
			})
			payload := []byte("http-context-handler-payload")
			ops := ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "ctx.txt", "text/plain", payload).
				close()
			ctx := context.WithValue(context.Background(), ucCtxKey{}, ctxValue)
			rec := ucServeCtx(fx.h, ctx, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			c.Check(rec.Code == http.StatusOK, "H2 ContextHandler status: %d %s", rec.Code, rec.Body.String())
			c.Check(strings.Contains(rec.Body.String(), "http-context-handler-payload"), "H2 payload executed via ContextHandler")
		}

		// ---- H3: Uploads disabled keeps the historical multipart behavior -
		{
			st := &ucState{}
			schema := ucMustSchema(st, nil, nil)
			legacy := handler.New(&handler.Config{Schema: schema}) // Uploads nil
			payload := []byte("legacy-multipart-starting-point")
			ops := ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})
			mp := ucNewMP().
				field("operations", ops).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "legacy.txt", "text/plain", payload).
				close()
			rec := ucServe(legacy, ucRequest("/graphql", mp.contentType(), mp.bytes()))
			c.Check(rec.Code == http.StatusOK, "H3 disabled multipart still HTTP 200: %d", rec.Code)
			c.Check(ucGraphQLErrors(rec.Body.String()), "H3 disabled multipart follows old unhandled path with GraphQL errors: %s", rec.Body.String())
			c.Check(st.callCount() == 0, "H3 upload resolver not wired when disabled, calls=%d", st.callCount())

			jsonBody, _ := json.Marshal(map[string]interface{}{
				"query":     ucQueryPlus,
				"variables": map[string]interface{}{"x": 41},
			})
			jrec := ucServe(legacy, ucRequest("/graphql", "application/json", jsonBody))
			c.Check(jrec.Code == http.StatusOK && strings.Contains(jrec.Body.String(), `"plus":42`), "H3 disabled JSON route unchanged: %s", jrec.Body.String())
			c.Check(st.plusCount() == 1, "H3 JSON plus called once")
		}

		// ---- H4: enabled handler keeps JSON / GET / urlencoded routes -----
		{
			fx := ucNewHarness(t, c, nil)
			jsonBody, _ := json.Marshal(map[string]interface{}{
				"query":     ucQueryPlus,
				"variables": map[string]interface{}{"x": 41},
			})
			jrec := ucServe(fx.h, ucRequest("/graphql", "application/json", jsonBody))
			c.Check(jrec.Code == http.StatusOK && strings.Contains(jrec.Body.String(), `"plus":42`), "H4 JSON route with Uploads enabled: %s", jrec.Body.String())

			greq := httptest.NewRequest(http.MethodGet, "/graphql?query="+url.QueryEscape(ucQueryPing), nil)
			grec := httptest.NewRecorder()
			fx.h.ServeHTTP(grec, greq)
			c.Check(grec.Code == http.StatusOK && strings.Contains(grec.Body.String(), `"ping":"pong"`), "H4 GET route unchanged: %s", grec.Body.String())

			form := url.Values{}
			form.Set("query", ucQueryPlus)
			form.Set("variables", `{"x":7}`)
			frec := ucServe(fx.h, ucRequest("/graphql", "application/x-www-form-urlencoded", []byte(form.Encode())))
			c.Check(frec.Code == http.StatusOK && strings.Contains(frec.Body.String(), `"plus":8`), "H4 urlencoded route unchanged: %s", frec.Body.String())
			c.Check(fx.st.plusCount() == 2, "H4 plus calls from JSON and form, got %d", fx.st.plusCount())
		}

		// ---- H5: two concurrent requests on one Handler stay isolated ----
		{
			fx := ucNewHarness(t, c, nil)
			payloads := []string{"iso-alpha-payload-0001", "iso-beta-payload-0002"}
			start := make(chan struct{})
			var wg sync.WaitGroup
			type isoResult struct {
				code    int
				body    string
				payload string
			}
			results := make(chan isoResult, len(payloads))
			for _, p := range payloads {
				wg.Add(1)
				go func(p string) {
					defer wg.Done()
					mp := ucNewMP().
						field("operations", ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
						field("map", `{"f":["variables.cover"]}`).
						file("f", "iso.txt", "text/plain", []byte(p)).
						close()
					req := ucRequest("/graphql", mp.contentType(), mp.bytes())
					<-start
					rec := httptest.NewRecorder()
					fx.h.ServeHTTP(rec, req)
					results <- isoResult{code: rec.Code, body: rec.Body.String(), payload: p}
				}(p)
			}
			close(start)
			wg.Wait()
			close(results)

			completed := 0
			for r := range results {
				completed++
				c.Check(r.code == http.StatusOK, "H5 isolation %s status %d body=%s", r.payload, r.code, r.body)
				c.Check(strings.Contains(r.body, "cover="+r.payload), "H5 response carries only this request payload (%s): %s", r.payload, r.body)
			}
			c.Check(completed == len(payloads), "H5 both concurrent requests completed")

			_, readings := fx.st.snapshot()
			got := map[string]int{}
			for _, r := range readings {
				if r.where == "cover" {
					got[string(r.data)]++
				}
			}
			for _, p := range payloads {
				c.Check(got[p] == 1, "H5 payload %s read exactly once across requests (count=%d)", p, got[p])
			}
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "H5 shared TempDir reclaimed after concurrent requests")
		}

		// ---- H6: truncated body over ServeHTTP is a 400 ------------------
		{
			fx := ucNewHarness(t, c, nil)
			mp := ucNewMP().
				field("operations", ucOpsJSON(ucQueryCoverOnly, map[string]interface{}{"cover": nil})).
				field("map", `{"f":["variables.cover"]}`).
				file("f", "trunc.txt", "text/plain", bytes.Repeat([]byte("x"), 256)).
				close()
			full := mp.bytes()
			body := full[:len(full)-64]
			rec := ucServe(fx.h, ucRequest("/graphql", mp.contentType(), body))
			c.Check(rec.Code == http.StatusBadRequest, "H6 truncated HTTP body -> 400, got %d %s", rec.Code, rec.Body.String())
			c.Check(fx.st.callCount() == 0, "H6 no resolver on truncation")
			c.Check(len(ucDirNames(c, fx.dir)) == 0, "H6 temp cleaned after truncation")
		}
	})
}
