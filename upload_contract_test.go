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
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
	"github.com/graphql-go/handler/task_support/taskcheck"
)

// watchdog bounds channel handshakes so a scheduling deadlock fails the test
// instead of hanging; ordering itself is driven by channels, never sleeps.
const upWatchdog = 20 * time.Second

// ---------------------------------------------------------------------------
// multipart / HTTP helpers
// ---------------------------------------------------------------------------

type upMultipart struct {
	buf bytes.Buffer
	mw  *multipart.Writer
}

func newUpMultipart() *upMultipart {
	m := &upMultipart{}
	m.mw = multipart.NewWriter(&m.buf)
	return m
}

func (m *upMultipart) field(name, value string) *upMultipart {
	if err := m.mw.WriteField(name, value); err != nil {
		panic(err)
	}
	return m
}

func (m *upMultipart) formFile(name, filename string, content []byte) *upMultipart {
	p, err := m.mw.CreateFormFile(name, filename)
	if err != nil {
		panic(err)
	}
	if _, err := p.Write(content); err != nil {
		panic(err)
	}
	return m
}

// customFile adds a file part with caller-controlled MIME headers.
func (m *upMultipart) customFile(hdr textproto.MIMEHeader, content []byte) *upMultipart {
	p, err := m.mw.CreatePart(hdr)
	if err != nil {
		panic(err)
	}
	if _, err := p.Write(content); err != nil {
		panic(err)
	}
	return m
}

func (m *upMultipart) body() []byte {
	if err := m.mw.Close(); err != nil {
		panic(err)
	}
	return m.buf.Bytes()
}

func (m *upMultipart) contentType() string { return m.mw.FormDataContentType() }

func upFileHeader(name, filename, contentType string, withContentType bool) textproto.MIMEHeader {
	h := make(textproto.MIMEHeader)
	h.Set("Content-Disposition", fmt.Sprintf(`form-data; name=%q; filename=%q`, name, filename))
	if withContentType {
		h.Set("Content-Type", contentType)
	}
	return h
}

func upRequest(t *testing.T, target string, body []byte, contentType string) *http.Request {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, target, bytes.NewReader(body))
	req.Header.Set("Content-Type", contentType)
	return req
}

func upServe(h *handler.Handler, ctx context.Context, req *http.Request) *httptest.ResponseRecorder {
	rec := httptest.NewRecorder()
	if ctx != nil {
		h.ContextHandler(ctx, rec, req)
	} else {
		h.ServeHTTP(rec, req)
	}
	return rec
}

func upReadAll(u *handler.Upload) ([]byte, error) {
	r, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer r.Close()
	return io.ReadAll(r)
}

func upDirNames(t *testing.T, dir string) []string {
	t.Helper()
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("ReadDir %s: %v", dir, err)
	}
	names := make([]string, 0, len(entries))
	for _, e := range entries {
		names = append(names, e.Name())
	}
	return names
}

func upDecodeErrors(t *testing.T, body []byte) []map[string]interface{} {
	t.Helper()
	var decoded struct {
		Errors []map[string]interface{} `json:"errors"`
	}
	if err := json.Unmarshal(body, &decoded); err != nil {
		t.Fatalf("decode GraphQL response %q: %v", string(body), err)
	}
	return decoded.Errors
}

func upOpsJSON(t *testing.T, ops map[string]interface{}) string {
	t.Helper()
	b, err := json.Marshal(ops)
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

// upInputType exercises nested input-object coercion of Upload fields.
var upInputType = graphql.NewInputObject(graphql.InputObjectConfig{
	Name: "UploadInput",
	Fields: graphql.InputObjectConfigFieldMap{
		"cover":  &graphql.InputObjectFieldConfig{Type: handler.UploadType},
		"copies": &graphql.InputObjectFieldConfig{Type: graphql.NewList(handler.UploadType)},
	},
})

// upHandler builds a Handler with the upload feature enabled and a schema
// whose publish mutation accepts the canonical Upload shapes.
func upHandler(t *testing.T, dir string, cb handler.ResultCallbackFn, mutate func(graphql.ResolveParams) (interface{}, error), queryExtra graphql.Fields) *handler.Handler {
	t.Helper()
	queryFields := graphql.Fields{
		"ping": &graphql.Field{
			Type: graphql.String,
			Resolve: func(graphql.ResolveParams) (interface{}, error) {
				return "pong", nil
			},
		},
	}
	for name, f := range queryExtra {
		queryFields[name] = f
	}
	if mutate == nil {
		mutate = func(graphql.ResolveParams) (interface{}, error) { return "OK", nil }
	}
	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Query: graphql.NewObject(graphql.ObjectConfig{Name: "Query", Fields: queryFields}),
		Mutation: graphql.NewObject(graphql.ObjectConfig{
			Name: "Mutation",
			Fields: graphql.Fields{
				"publish": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
						"input":  &graphql.ArgumentConfig{Type: upInputType},
						"file":   &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: mutate,
				},
			},
		}),
	})
	if err != nil {
		t.Fatalf("build schema: %v", err)
	}
	cfg := &handler.Config{
		Schema:  &schema,
		Pretty:  false,
		Uploads: &handler.UploadConfig{TempDir: dir},
	}
	if cb != nil {
		cfg.ResultCallbackFn = cb
	}
	return handler.New(cfg)
}

// upCursorProbe opens two references independently, verifies shared bytes
// from the start, and proves closing one cursor leaves the other usable and
// that repeated Close is safe.
func upCursorProbe(a, b *handler.Upload, want []byte) (bool, string) {
	r1, err := a.Open()
	if err != nil {
		return false, "open reference A: " + err.Error()
	}
	defer r1.Close()
	r2, err := b.Open()
	if err != nil {
		return false, "open reference B: " + err.Error()
	}
	defer r2.Close()

	prefixLen := 14
	if len(want) < prefixLen {
		prefixLen = len(want)
	}
	p1 := make([]byte, prefixLen)
	if _, err := io.ReadFull(r1, p1); err != nil {
		return false, "read A prefix: " + err.Error()
	}
	if !bytes.Equal(p1, want[:prefixLen]) {
		return false, fmt.Sprintf("A prefix %q != want %q", p1, want[:prefixLen])
	}
	p2 := make([]byte, prefixLen)
	if _, err := io.ReadFull(r2, p2); err != nil {
		return false, "read B prefix: " + err.Error()
	}
	if !bytes.Equal(p2, want[:prefixLen]) {
		return false, "B prefix differs from payload"
	}

	if err := r1.Close(); err != nil {
		return false, "close A: " + err.Error()
	}
	rest, err := io.ReadAll(r2)
	if err != nil {
		return false, "read B remainder after closing A: " + err.Error()
	}
	got := append(append([]byte{}, p2...), rest...)
	if !bytes.Equal(got, want) {
		return false, "B full content differs from payload"
	}
	if err := r2.Close(); err != nil {
		return false, "close B: " + err.Error()
	}
	if err := r2.Close(); err != nil {
		return false, "repeated Close is not safe: " + err.Error()
	}
	return true, ""
}

// ---------------------------------------------------------------------------
// Group 1: association semantics and form-level validation
// ---------------------------------------------------------------------------

func TestUploadAssociation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		dir := t.TempDir()
		payload := bytes.Repeat([]byte("ASSOC-PAYLOAD-"), 2000) // 28 KiB

		var mu sync.Mutex
		var gotUploads []*handler.Upload
		cursorOK := false
		cursorDetail := "probe did not run"

		mutate := func(p graphql.ResolveParams) (interface{}, error) {
			cover, ok := p.Args["cover"].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("cover argument type %T", p.Args["cover"])
			}
			copies, ok := p.Args["copies"].([]interface{})
			if !ok || len(copies) != 2 {
				return nil, fmt.Errorf("copies argument unexpected: %#v", p.Args["copies"])
			}
			second, ok := copies[1].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("copies[1] type %T", copies[1])
			}
			mu.Lock()
			gotUploads = append(gotUploads, cover, second)
			mu.Unlock()

			if cover != second {
				cursorOK = false
				cursorDetail = "two mapped targets received distinct *Upload pointers"
				return nil, errors.New(cursorDetail)
			}
			okProbe, detail := upCursorProbe(cover, second, payload)
			cursorOK = okProbe
			cursorDetail = detail
			if !okProbe {
				return nil, errors.New(detail)
			}
			return "ASSOC_OK", nil
		}
		h := upHandler(t, dir, nil, mutate, nil)

		// A: file part arrives BEFORE operations/map; one file maps to two
		// positions (scalar + list element); custom part content type.
		mbA := newUpMultipart()
		hdrA := upFileHeader("f", "assoc report.txt", "text/plain; charset=utf-8", true)
		mbA.customFile(hdrA, payload)
		opsA := map[string]interface{}{
			"query":     `mutation Assoc($cover: Upload, $copies: [Upload]) { publish(cover: $cover, copies: $copies) }`,
			"variables": map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}},
		}
		mbA.field("operations", upOpsJSON(t, opsA))
		mbA.field("map", `{"f":["variables.cover","variables.copies.1"]}`)
		bodyA := mbA.body()
		ctA := mbA.contentType()

		recA := upServe(h, nil, upRequest(t, "/graphql", bodyA, ctA))
		c.Check(recA.Code == http.StatusOK, "A file-first double reference status=%d body=%s", recA.Code, recA.Body.String())
		c.Check(strings.Contains(recA.Body.String(), "ASSOC_OK"), "A resolver summary missing: %s", recA.Body.String())
		c.Check(cursorOK, "A independent-cursor/double-reference probe: %s", cursorDetail)

		mu.Lock()
		ups := append([]*handler.Upload(nil), gotUploads...)
		mu.Unlock()
		c.Check(len(ups) == 2, "A resolver saw exactly two references, got %d", len(ups))
		if len(ups) == 2 {
			c.Check(ups[0] == ups[1], "A both targets must receive the same *Upload")
			c.Check(ups[0].Filename == "assoc report.txt", "A filename metadata=%q", ups[0].Filename)
			c.Check(ups[0].ContentType == "text/plain; charset=utf-8", "A Content-Type must follow part header, got %q", ups[0].ContentType)
			c.Check(ups[0].Size == int64(len(payload)), "A Size=%d want %d", ups[0].Size, len(payload))
			_, openErr := ups[0].Open()
			c.Check(errors.Is(openErr, handler.ErrUploadClosed), "A Open after request must be ErrUploadClosed, got %v", openErr)
		}
		namesA := upDirNames(t, dir)
		c.Check(len(namesA) == 0, "A spool files removed after request, remaining=%v", namesA)

		// B: nested input object plus list coercion through the unmodified engine.
		dirB := t.TempDir()
		payloadB := bytes.Repeat([]byte("NESTED-INPUT-BYTES-"), 1500)
		var bMu sync.Mutex
		var bUps []*handler.Upload
		bProbeOK := false
		bProbeDetail := "probe did not run"
		mutateB := func(p graphql.ResolveParams) (interface{}, error) {
			in, ok := p.Args["input"].(map[string]interface{})
			if !ok {
				return nil, fmt.Errorf("input argument type %T", p.Args["input"])
			}
			cover, _ := in["cover"].(*handler.Upload)
			copies, _ := in["copies"].([]interface{})
			if cover == nil || len(copies) != 2 {
				return nil, fmt.Errorf("nested shape wrong: cover=%v copies=%#v", cover != nil, in["copies"])
			}
			second, _ := copies[1].(*handler.Upload)
			if copies[0] != nil {
				return nil, fmt.Errorf("untargeted copies[0] must remain JSON null, got %#v", copies[0])
			}
			bMu.Lock()
			bUps = append(bUps, cover, second)
			bMu.Unlock()
			okProbe, detail := upCursorProbe(cover, second, payloadB)
			bProbeOK, bProbeDetail = okProbe, detail
			if !okProbe {
				return nil, errors.New(detail)
			}
			return "NESTED_OK", nil
		}
		hB := upHandler(t, dirB, nil, mutateB, nil)
		mbB := newUpMultipart()
		mbB.formFile("f", "nested.bin", payloadB)
		opsB := map[string]interface{}{
			"query": `mutation Nested($input: UploadInput!) { publish(input: $input) }`,
			"variables": map[string]interface{}{
				"input": map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}},
			},
		}
		mbB.field("operations", upOpsJSON(t, opsB))
		mbB.field("map", `{"f":["variables.input.cover","variables.input.copies.1"]}`)
		bodyB := mbB.body()
		recB := upServe(hB, nil, upRequest(t, "/graphql", bodyB, mbB.contentType()))
		c.Check(recB.Code == http.StatusOK, "B nested input status=%d body=%s", recB.Code, recB.Body.String())
		c.Check(strings.Contains(recB.Body.String(), "NESTED_OK"), "B nested summary missing: %s", recB.Body.String())
		c.Check(bProbeOK, "B nested cursor probe: %s", bProbeDetail)
		bMu.Lock()
		bCount := len(bUps)
		bSame := bCount == 2 && bUps[0] == bUps[1]
		bCT := ""
		if bCount == 2 {
			bCT = bUps[0].ContentType
		}
		bMu.Unlock()
		c.Check(bCount == 2 && bSame, "B nested mapping delivered one shared pointer twice (count=%d)", bCount)
		c.Check(bCT == "application/octet-stream", "B default form-file Content-Type=%q", bCT)
		c.Check(len(upDirNames(t, dirB)) == 0, "B cleanup remaining=%v", upDirNames(t, dirB))

		// C: empty file is readable, Size 0, metadata intact.
		dirC := t.TempDir()
		var emptyU *handler.Upload
		emptyMut := func(p graphql.ResolveParams) (interface{}, error) {
			u, ok := p.Args["file"].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("file argument type %T", p.Args["file"])
			}
			emptyU = u
			data, err := upReadAll(u)
			if err != nil {
				return nil, err
			}
			if len(data) != 0 || u.Size != 0 {
				return nil, fmt.Errorf("empty upload read=%d size=%d", len(data), u.Size)
			}
			return "EMPTY_OK", nil
		}
		hC := upHandler(t, dirC, nil, emptyMut, nil)
		mbC := newUpMultipart()
		mbC.formFile("f", "empty.txt", []byte{})
		opsC := map[string]interface{}{
			"query":     `mutation Empty($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}
		mbC.field("operations", upOpsJSON(t, opsC))
		mbC.field("map", `{"f":["variables.file"]}`)
		recC := upServe(hC, nil, upRequest(t, "/graphql", mbC.body(), mbC.contentType()))
		c.Check(recC.Code == http.StatusOK && strings.Contains(recC.Body.String(), "EMPTY_OK"),
			"C empty file status=%d body=%s", recC.Code, recC.Body.String())
		c.Check(emptyU != nil && emptyU.Size == 0 && emptyU.Filename == "empty.txt", "C empty metadata=%+v", emptyU)
		c.Check(len(upDirNames(t, dirC)) == 0, "C cleanup remaining=%v", upDirNames(t, dirC))

		// D: a query string on the URL must not supply or bypass anything;
		// only operations parameters are authoritative for this request.
		urlCalls := atomic.Int64{}
		hD := upHandler(t, dir, nil, mutate, graphql.Fields{
			"urlMarker": &graphql.Field{
				Type: graphql.String,
				Resolve: func(graphql.ResolveParams) (interface{}, error) {
					urlCalls.Add(1)
					return "URL_MARKER_RAN", nil
				},
			},
		})
		reqD := upRequest(t, "/graphql?query=%7BurlMarker%7D", bodyA, ctA)
		recD := upServe(hD, nil, reqD)
		c.Check(recD.Code == http.StatusOK, "D URL-bypass status=%d body=%s", recD.Code, recD.Body.String())
		c.Check(strings.Contains(recD.Body.String(), "ASSOC_OK"), "D operations query must execute: %s", recD.Body.String())
		c.Check(urlCalls.Load() == 0, "D URL query resolver must not run, calls=%d", urlCalls.Load())
		c.Check(!strings.Contains(recD.Body.String(), "URL_MARKER_RAN"), "D URL query result must not appear in response")

		// E: the full contract-violation battery -> HTTP 400, never a resolver call.
		badCalls := atomic.Int64{}
		hBad := upHandler(t, t.TempDir(), nil, func(graphql.ResolveParams) (interface{}, error) {
			badCalls.Add(1)
			return "MUST_NOT_RUN", nil
		}, nil)
		validOps := func(variables map[string]interface{}) string {
			return upOpsJSON(t, map[string]interface{}{
				"query":     `mutation Bad($file: Upload) { publish(file: $file) }`,
				"variables": variables,
			})
		}
		fileVars := map[string]interface{}{"file": nil}
		pairVars := map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}}

		runBad := func(name string, body []byte, ct string) {
			before := badCalls.Load()
			rec := upServe(hBad, nil, upRequest(t, "/graphql", body, ct))
			c.Check(rec.Code == http.StatusBadRequest, "bad case %q: expected 400, got %d body=%s", name, rec.Code, rec.Body.String())
			c.Check(badCalls.Load() == before, "bad case %q invoked the resolver (delta=%d)", name, badCalls.Load()-before)
		}
		badMP := func() *upMultipart { return newUpMultipart() }

		// invalid JSON / wrong shapes for operations and map
		m := badMP()
		m.field("operations", "{not-json").field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("operations-invalid-json", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{bad-json`).formFile("f", "a.txt", []byte("x"))
		runBad("map-invalid-json", m.body(), m.contentType())

		m = badMP()
		m.field("operations", `[1,2,3]`).field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("operations-not-object", m.body(), m.contentType())

		m = badMP()
		m.field("operations", `null`).field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("operations-null", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `[1,2]`).formFile("f", "a.txt", []byte("x"))
		runBad("map-not-object", m.body(), m.contentType())

		// path grammar and traversal rules
		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["query"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("path-without-variables-prefix", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("path-too-short", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.missing"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("missing-object-key", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(pairVars)).field("map", `{"f":["variables.copies.01"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("array-index-leading-zero", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(pairVars)).field("map", `{"f":["variables.copies.2"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("array-index-out-of-range", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(pairVars)).field("map", `{"f":["variables.copies.x"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("array-index-non-numeric", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(map[string]interface{}{"file": "already-set"})).field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("target-not-null", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file.leaf"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("traverse-through-null", m.body(), m.contentType())

		// file/map correspondence
		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"ghost":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("missing-file-for-map-key", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"]}`).
			formFile("f", "a.txt", []byte("x")).formFile("extra", "b.txt", []byte("y"))
		runBad("extra-file-not-in-map", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"]}`).
			formFile("f", "a.txt", []byte("x")).formFile("f", "dup.txt", []byte("zz"))
		runBad("duplicate-file-field", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file","variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("duplicate-target-in-one-list", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"],"g":["variables.file"]}`).
			formFile("f", "a.txt", []byte("x")).formFile("g", "b.txt", []byte("y"))
		runBad("duplicate-target-across-files", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":[]}`).formFile("f", "a.txt", []byte("x"))
		runBad("empty-reference-list", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":"variables.file"}`).formFile("f", "a.txt", []byte("x"))
		runBad("map-value-not-array", m.body(), m.contentType())

		// fields must each appear once
		m = badMP()
		m.field("operations", validOps(fileVars)).field("operations", validOps(fileVars)).
			field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("duplicate-operations-field", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"]}`).field("map", `{"f":["variables.file"]}`).
			formFile("f", "a.txt", []byte("x"))
		runBad("duplicate-map-field", m.body(), m.contentType())

		m = badMP()
		m.field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("missing-operations-field", m.body(), m.contentType())

		m = badMP()
		m.field("operations", validOps(fileVars)).formFile("f", "a.txt", []byte("x"))
		runBad("missing-map-field", m.body(), m.contentType())

		// framing / transport
		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"]}`).formFile("f", "a.txt", []byte("x"))
		runBad("missing-boundary-parameter", m.body(), "multipart/form-data")

		truncPayload := []byte("TRUNCATE-ME-PAYLOAD-0123456789")
		m = badMP()
		m.field("operations", validOps(fileVars)).field("map", `{"f":["variables.file"]}`).formFile("f", "trunc.txt", truncPayload)
		full := m.body()
		fullCT := m.contentType()
		payloadAt := bytes.Index(full, truncPayload)
		c.Check(payloadAt >= 0, "truncation fixture contains payload marker")
		runBad("truncated-inside-file-body", full[:payloadAt+4], fullCT)
		runBad("truncated-final-tail-byte", full[:len(full)-1], fullCT)

		c.Check(badCalls.Load() == 0, "no resolver may run for any malformed request, total calls=%d", badCalls.Load())
	})
}

// ---------------------------------------------------------------------------
// Group 2: lifetime, callbacks, cleanup, cancellation interleaving
// ---------------------------------------------------------------------------

func TestUploadLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// L1: Uploads stay readable while the ResultCallbackFn runs; a reader
		// left open by the callback is closed/invalidated by the Handler and
		// every spool file is removed before ServeHTTP/ContextHandler returns.
		dir := t.TempDir()
		payload := bytes.Repeat([]byte("LIFETIME-CALLBACK-"), 600)
		var mu sync.Mutex
		var ups []*handler.Upload
		cbOK := false
		cbDetail := "callback was not invoked"
		var stashed io.ReadCloser
		var cbEntries []string

		h := upHandler(t, dir, func(ctx context.Context, p *graphql.Params, res *graphql.Result, body []byte) {
			mu.Lock()
			mine := append([]*handler.Upload(nil), ups...)
			mu.Unlock()
			if len(mine) != 1 {
				cbDetail = fmt.Sprintf("callback saw %d uploads", len(mine))
				return
			}
			u := mine[0]
			data, err := upReadAll(u)
			if err != nil {
				cbDetail = "callback read failed: " + err.Error()
				return
			}
			if !bytes.Equal(data, payload) {
				cbDetail = "callback read content mismatch"
				return
			}
			// Open a second reader inside the callback and deliberately leave
			// it open; the Handler lifecycle must close it.
			r2, err := u.Open()
			if err != nil {
				cbDetail = "callback extra Open failed: " + err.Error()
				return
			}
			stashed = r2
			entries, err := os.ReadDir(dir)
			if err != nil {
				cbDetail = "callback ReadDir: " + err.Error()
				return
			}
			for _, e := range entries {
				cbEntries = append(cbEntries, e.Name())
			}
			if res.HasErrors() || len(body) == 0 || p.RequestString == "" {
				cbDetail = "callback received inconsistent params/result/body"
				return
			}
			cbOK = true
		}, func(p graphql.ResolveParams) (interface{}, error) {
			u := p.Args["file"].(*handler.Upload)
			mu.Lock()
			ups = append(ups, u)
			mu.Unlock()
			data, err := upReadAll(u)
			if err != nil {
				return nil, err
			}
			if !bytes.Equal(data, payload) {
				return nil, errors.New("resolver payload mismatch")
			}
			return "LIFE_OK", nil
		}, nil)

		mb := newUpMultipart()
		mb.formFile("f", "life.txt", payload)
		ops := map[string]interface{}{
			"query":     `mutation Life($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}
		mb.field("operations", upOpsJSON(t, ops))
		mb.field("map", `{"f":["variables.file"]}`)
		rec := upServe(h, nil, upRequest(t, "/graphql", mb.body(), mb.contentType()))
		c.Check(rec.Code == http.StatusOK, "L1 status=%d body=%s", rec.Code, rec.Body.String())
		c.Check(strings.Contains(rec.Body.String(), "LIFE_OK"), "L1 response missing marker: %s", rec.Body.String())
		c.Check(cbOK, "L1 callback could read Uploads: %s", cbDetail)
		c.Check(len(cbEntries) == 1, "L1 exactly one spool file present during callback: %v", cbEntries)
		if stashed != nil {
			n, err := stashed.Read(make([]byte, 16))
			c.Check(errors.Is(err, handler.ErrUploadClosed), "L1 callback-opened reader must be invalid after return (n=%d err=%v)", n, err)
			c.Check(stashed.Close() == nil, "L1 Close on invalidated reader must be safe and idempotent")
		} else {
			c.Check(false, "L1 callback did not stash a reader")
		}
		mu.Lock()
		var lifeU *handler.Upload
		if len(ups) > 0 {
			lifeU = ups[0]
		}
		mu.Unlock()
		if lifeU != nil {
			_, err := lifeU.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "L1 Upload.Open after Handler return: %v", err)
		}
		c.Check(len(upDirNames(t, dir)) == 0, "L1 spool directory reclaimed: %v", upDirNames(t, dir))

		// L2: a resolver error keeps the GraphQL JSON error format (HTTP 200)
		// and still triggers full resource cleanup.
		dirErr := t.TempDir()
		var errU *handler.Upload
		hErr := upHandler(t, dirErr, nil, func(p graphql.ResolveParams) (interface{}, error) {
			errU = p.Args["file"].(*handler.Upload)
			return nil, errors.New("resolver-says-boom")
		}, nil)
		mbE := newUpMultipart()
		mbE.formFile("f", "e.txt", []byte("error-path-bytes"))
		opsE := map[string]interface{}{
			"query":     `mutation LifeErr($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}
		mbE.field("operations", upOpsJSON(t, opsE))
		mbE.field("map", `{"f":["variables.file"]}`)
		recE := upServe(hErr, nil, upRequest(t, "/graphql", mbE.body(), mbE.contentType()))
		c.Check(recE.Code == http.StatusOK, "L2 GraphQL errors keep HTTP 200, got %d body=%s", recE.Code, recE.Body.String())
		errs := upDecodeErrors(t, recE.Body.Bytes())
		c.Check(len(errs) >= 1 && strings.Contains(fmt.Sprint(errs[0]["message"]), "resolver-says-boom"),
			"L2 response must carry the resolver error in GraphQL format: %v", errs)
		if errU != nil {
			_, openErr := errU.Open()
			c.Check(errors.Is(openErr, handler.ErrUploadClosed), "L2 Upload invalid after resolver error: %v", openErr)
		}
		c.Check(len(upDirNames(t, dirErr)) == 0, "L2 cleanup remaining=%v", upDirNames(t, dirErr))

		// L3: a panic unwinding through the Handler (here: the user callback)
		// must clean up and must propagate instead of becoming a success.
		dirPanic := t.TempDir()
		var panicU *handler.Upload
		hPanic := upHandler(t, dirPanic, func(context.Context, *graphql.Params, *graphql.Result, []byte) {
			panic("callback-panic-marker-42")
		}, func(p graphql.ResolveParams) (interface{}, error) {
			panicU = p.Args["file"].(*handler.Upload)
			return "PANIC_OK", nil
		}, nil)
		mbP := newUpMultipart()
		mbP.formFile("f", "p.txt", []byte("panic-path-bytes"))
		opsP := map[string]interface{}{
			"query":     `mutation LifePanic($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}
		mbP.field("operations", upOpsJSON(t, opsP))
		mbP.field("map", `{"f":["variables.file"]}`)
		reqP := upRequest(t, "/graphql", mbP.body(), mbP.contentType())
		var recovered interface{}
		func() {
			defer func() { recovered = recover() }()
			hPanic.ServeHTTP(httptest.NewRecorder(), reqP)
		}()
		c.Check(recovered != nil && strings.Contains(fmt.Sprint(recovered), "callback-panic-marker-42"),
			"L3 panic must propagate to the caller, recovered=%v", recovered)
		if panicU != nil {
			_, openErr := panicU.Open()
			c.Check(errors.Is(openErr, handler.ErrUploadClosed), "L3 Upload cleaned during panic unwind: %v", openErr)
		}
		c.Check(len(upDirNames(t, dirPanic)) == 0, "L3 temp files removed during panic unwind: %v", upDirNames(t, dirPanic))

		// L4: context cancellation invalidates Uploads and open readers while
		// the resolver is still waiting; Open/Read interleave is linearized.
		upCancelInterleave(t, c)

		// L5: explicit context path (ContextHandler) with a context already
		// canceled before the call still returns and cleans up. The engine
		// may let its internal resolver goroutine wind down independently;
		// this scenario only observes Handler completion and spool reclamation.
		dirPre := t.TempDir()
		hPre := upHandler(t, dirPre, nil, func(graphql.ResolveParams) (interface{}, error) {
			return "PRE_OK", nil
		}, nil)
		mbPre := newUpMultipart()
		mbPre.formFile("f", "pre.txt", []byte("pre-cancel-bytes"))
		opsPre := map[string]interface{}{
			"query":     `mutation PreCancel($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}
		mbPre.field("operations", upOpsJSON(t, opsPre))
		mbPre.field("map", `{"f":["variables.file"]}`)
		preBody := mbPre.body()
		preCT := mbPre.contentType()
		ctxPre, cancelPre := context.WithCancel(context.Background())
		cancelPre()
		donePre := make(chan struct{})
		go func() {
			hPre.ContextHandler(ctxPre, httptest.NewRecorder(), upRequest(t, "/graphql", preBody, preCT))
			close(donePre)
		}()
		select {
		case <-donePre:
		case <-time.After(upWatchdog):
			c.Check(false, "L5 handler did not return with already-canceled context")
		}
		c.Check(len(upDirNames(t, dirPre)) == 0, "L5 cleanup after pre-canceled context: %v", upDirNames(t, dirPre))
	})
}

// upCancelInterleave coordinates cancellation against Open/Read with channels
// and no timing sleeps.
func upCancelInterleave(t *testing.T, c *taskcheck.C) {
	t.Helper()
	dir := t.TempDir()
	payload := []byte("CANCEL-INTERLEAVE-PAYLOAD-0123456789-END")

	// --- L4a: one reader opened and read before cancel; it must fail after ---
	entered := make(chan *handler.Upload, 1)
	readerReady := make(chan io.ReadCloser, 1)
	prefixReady := make(chan []byte, 1)

	mutateA := func(p graphql.ResolveParams) (interface{}, error) {
		u := p.Args["file"].(*handler.Upload)
		entered <- u
		r, err := u.Open()
		if err != nil {
			return nil, err
		}
		readerReady <- r
		prefix := make([]byte, 16)
		n, err := io.ReadFull(r, prefix)
		if err != nil {
			return nil, err
		}
		prefixReady <- append([]byte(nil), prefix[:n]...)
		<-p.Context.Done() // resolver remains blocked until cancellation
		return "canceled", nil
	}
	hA := upHandler(t, dir, nil, mutateA, nil)
	mbA := newUpMultipart()
	mbA.formFile("f", "cancel.txt", payload)
	opsA := map[string]interface{}{
		"query":     `mutation CancelA($file: Upload) { publish(file: $file) }`,
		"variables": map[string]interface{}{"file": nil},
	}
	mbA.field("operations", upOpsJSON(t, opsA))
	mbA.field("map", `{"f":["variables.file"]}`)

	ctxA, cancelA := context.WithCancel(context.Background())
	defer cancelA()
	recA := httptest.NewRecorder()
	doneA := make(chan struct{})
	go func() {
		hA.ContextHandler(ctxA, recA, upRequest(t, "/graphql", mbA.body(), mbA.contentType()))
		close(doneA)
	}()

	var uA *handler.Upload
	select {
	case uA = <-entered:
	case <-time.After(upWatchdog):
		c.Check(false, "L4a resolver never entered")
		return
	}
	var rA io.ReadCloser
	select {
	case rA = <-readerReady:
	case <-time.After(upWatchdog):
		c.Check(false, "L4a reader never opened")
		return
	}
	var prefixA []byte
	select {
	case prefixA = <-prefixReady:
	case <-time.After(upWatchdog):
		c.Check(false, "L4a prefix read never completed")
		return
	}
	c.Check(bytes.Equal(prefixA, payload[:16]), "L4a pre-cancel read completed with correct prefix=%q", prefixA)

	cancelA()
	select {
	case <-doneA:
	case <-time.After(upWatchdog):
		c.Check(false, "L4a handler did not return after cancellation")
		return
	}

	// After full Handler teardown every handle must be dead.
	_, openErr := uA.Open()
	c.Check(errors.Is(openErr, handler.ErrUploadClosed), "L4a Open after cancel+teardown: %v", openErr)
	n, readErr := rA.Read(make([]byte, 16))
	c.Check(errors.Is(readErr, handler.ErrUploadClosed), "L4a held reader Read after cancel: n=%d err=%v", n, readErr)
	c.Check(rA.Close() == nil, "L4a held reader repeated Close safe")
	c.Check(recA.Code == http.StatusOK, "L4a GraphQL cancellation result still uses normal HTTP status: %d", recA.Code)
	c.Check(len(upDirNames(t, dir)) == 0, "L4a spool removed after cancel: %v", upDirNames(t, dir))

	// --- L4b: hammer Open/Read concurrently with cancellation; every outcome
	// must be either a completed pre-invalidation operation or ErrUploadClosed,
	// and no handle may survive teardown. Run under -race as well. ---
	dirB := t.TempDir()
	enteredB := make(chan *handler.Upload, 1)
	mutateB := func(p graphql.ResolveParams) (interface{}, error) {
		u := p.Args["file"].(*handler.Upload)
		enteredB <- u
		<-p.Context.Done()
		return "canceled-race", nil
	}
	hB := upHandler(t, dirB, nil, mutateB, nil)
	mbB := newUpMultipart()
	mbB.formFile("f", "race.txt", bytes.Repeat([]byte("RACE-CANCEL-"), 200))
	opsB := map[string]interface{}{
		"query":     `mutation CancelB($file: Upload) { publish(file: $file) }`,
		"variables": map[string]interface{}{"file": nil},
	}
	mbB.field("operations", upOpsJSON(t, opsB))
	mbB.field("map", `{"f":["variables.file"]}`)

	ctxB, cancelB := context.WithCancel(context.Background())
	defer cancelB()
	doneB := make(chan struct{})
	go func() {
		hB.ContextHandler(ctxB, httptest.NewRecorder(), upRequest(t, "/graphql", mbB.body(), mbB.contentType()))
		close(doneB)
	}()

	var uB *handler.Upload
	select {
	case uB = <-enteredB:
	case <-time.After(upWatchdog):
		c.Check(false, "L4b resolver never entered")
		return
	}

	raceStarted := make(chan struct{})
	var raceWG sync.WaitGroup
	raceWG.Add(1)
	go func() {
		defer raceWG.Done()
		close(raceStarted)
		for i := 0; i < 2000; i++ {
			r, err := uB.Open()
			if err != nil {
				c.Check(errors.Is(err, handler.ErrUploadClosed), "L4b concurrent Open unexpected error: %v", err)
				continue
			}
			buf := make([]byte, 1)
			if _, rerr := r.Read(buf); rerr != nil && !errors.Is(rerr, handler.ErrUploadClosed) && !errors.Is(rerr, io.EOF) {
				c.Check(false, "L4b concurrent Read unexpected error: %v", rerr)
			}
			_ = r.Close()
		}
	}()
	<-raceStarted
	cancelB()
	select {
	case <-doneB:
	case <-time.After(upWatchdog):
		c.Check(false, "L4b handler did not return after cancellation")
	}
	raceWG.Wait()

	_, errAfter := uB.Open()
	c.Check(errors.Is(errAfter, handler.ErrUploadClosed), "L4b Open after teardown must be ErrUploadClosed: %v", errAfter)
	c.Check(len(upDirNames(t, dirB)) == 0, "L4b spool removed after race cancel: %v", upDirNames(t, dirB))
}

// ---------------------------------------------------------------------------
// Group 3: HTTP production path, error layers, isolation, transport parity
// ---------------------------------------------------------------------------

func TestUploadHTTP(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		dir := t.TempDir()
		payload := bytes.Repeat([]byte("HTTP-CANONICAL-CONTENT-"), 1000)

		var httpMu sync.Mutex
		var httpUps []*handler.Upload
		calls := atomic.Int64{}
		canonicalMutate := func(p graphql.ResolveParams) (interface{}, error) {
			calls.Add(1)
			cover, ok := p.Args["cover"].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("cover type %T", p.Args["cover"])
			}
			copies, ok := p.Args["copies"].([]interface{})
			if !ok || len(copies) != 2 {
				return nil, fmt.Errorf("copies=%#v", p.Args["copies"])
			}
			second, ok := copies[1].(*handler.Upload)
			if !ok {
				return nil, fmt.Errorf("copies[1] type %T", copies[1])
			}
			httpMu.Lock()
			httpUps = append(httpUps, cover, second)
			httpMu.Unlock()
			a, err := upReadAll(cover)
			if err != nil {
				return nil, err
			}
			b, err := upReadAll(second)
			if err != nil {
				return nil, err
			}
			if !bytes.Equal(a, payload) || !bytes.Equal(b, payload) {
				return nil, errors.New("canonical dual-reference content mismatch")
			}
			return fmt.Sprintf("HTTP_OK bytes=%d", len(a)), nil
		}
		h := upHandler(t, dir, nil, canonicalMutate, nil)

		canonicalBody := func() ([]byte, string) {
			mb := newUpMultipart()
			mb.field("operations", upOpsJSON(t, map[string]interface{}{
				"query":     `mutation Canonical($cover: Upload, $copies: [Upload]) { publish(cover: $cover, copies: $copies) }`,
				"variables": map[string]interface{}{"cover": nil, "copies": []interface{}{nil, nil}},
			}))
			mb.field("map", `{"f":["variables.cover","variables.copies.1"]}`)
			mb.formFile("f", "canonical.txt", payload)
			return mb.body(), mb.contentType()
		}

		// H1a: ServeHTTP production path with the exact spec example.
		body1, ct1 := canonicalBody()
		rec1 := upServe(h, nil, upRequest(t, "/graphql", body1, ct1))
		c.Check(rec1.Code == http.StatusOK, "H1a ServeHTTP status=%d body=%s", rec1.Code, rec1.Body.String())
		c.Check(strings.Contains(rec1.Body.String(), "HTTP_OK bytes="), "H1a response=%s", rec1.Body.String())
		c.Check(strings.Contains(rec1.Body.String(), fmt.Sprintf("bytes=%d", len(payload))), "H1a byte count in response: %s", rec1.Body.String())

		// H1b: explicit-context ContextHandler is the same production path.
		body2, ct2 := canonicalBody()
		rec2 := upServe(h, context.Background(), upRequest(t, "/graphql", body2, ct2))
		c.Check(rec2.Code == http.StatusOK, "H1b ContextHandler status=%d body=%s", rec2.Code, rec2.Body.String())
		c.Check(strings.Contains(rec2.Body.String(), "HTTP_OK"), "H1b response=%s", rec2.Body.String())
		c.Check(calls.Load() == 2, "H1 both entry points executed the resolver twice, calls=%d", calls.Load())

		// Post-request invalidation for every reference captured across H1.
		httpMu.Lock()
		allUps := append([]*handler.Upload(nil), httpUps...)
		httpMu.Unlock()
		c.Check(len(allUps) == 4, "H1 captured 4 references (2 requests x 2), got %d", len(allUps))
		for i, u := range allUps {
			_, err := u.Open()
			c.Check(errors.Is(err, handler.ErrUploadClosed), "H1 reference %d invalid after request: %v", i, err)
		}
		c.Check(len(upDirNames(t, dir)) == 0, "H1 shared spool dir reclaimed after both requests: %v", upDirNames(t, dir))

		// H2: two distinct error layers.
		//  (a) form contract error -> plain HTTP 400, no GraphQL envelope.
		formCalls := atomic.Int64{}
		hFormBad := upHandler(t, t.TempDir(), nil, func(graphql.ResolveParams) (interface{}, error) {
			formCalls.Add(1)
			return "NO", nil
		}, nil)
		mbBad := newUpMultipart()
		mbBad.field("operations", upOpsJSON(t, map[string]interface{}{
			"query":     `mutation FormBad($file: Upload) { publish(file: $file) }`,
			"variables": map[string]interface{}{"file": nil},
		}))
		mbBad.field("map", `{"f":["variables.file","variables.file"]}`)
		mbBad.formFile("f", "x.txt", []byte("x"))
		recForm := upServe(hFormBad, nil, upRequest(t, "/graphql", mbBad.body(), mbBad.contentType()))
		c.Check(recForm.Code == http.StatusBadRequest, "H2a form error must be 400, got %d", recForm.Code)
		c.Check(!strings.Contains(recForm.Body.String(), `"errors"`), "H2a form error must not be a GraphQL envelope: %s", recForm.Body.String())
		c.Check(formCalls.Load() == 0, "H2a resolver must not run for form errors")

		//  (b) GraphQL validation error on a well-formed upload -> 200 + errors.
		gqlCalls := atomic.Int64{}
		hGQLErr := upHandler(t, t.TempDir(), nil, func(graphql.ResolveParams) (interface{}, error) {
			gqlCalls.Add(1)
			return "NO", nil
		}, nil)
		mbGQL := newUpMultipart()
		mbGQL.field("operations", upOpsJSON(t, map[string]interface{}{
			"query":     `mutation GraphQLBad { noSuchFieldAnywhere }`,
			"variables": map[string]interface{}{"file": nil},
		}))
		mbGQL.field("map", `{"f":["variables.file"]}`)
		mbGQL.formFile("f", "x.txt", []byte("x"))
		recGQL := upServe(hGQLErr, nil, upRequest(t, "/graphql", mbGQL.body(), mbGQL.contentType()))
		c.Check(recGQL.Code == http.StatusOK, "H2b GraphQL validation errors keep 200, got %d body=%s", recGQL.Code, recGQL.Body.String())
		gqlErrs := upDecodeErrors(t, recGQL.Body.Bytes())
		c.Check(len(gqlErrs) > 0, "H2b response must carry GraphQL errors: %s", recGQL.Body.String())
		c.Check(gqlCalls.Load() == 0, "H2b validation failure must not invoke resolver")

		//  (c) the engine still type-checks injected values: an Int variable
		//  fed through an Upload-mapped slot is rejected as a GraphQL error.
		hType := upHandler(t, t.TempDir(), nil, func(graphql.ResolveParams) (interface{}, error) {
			return "NO", nil
		}, nil)
		mbType := newUpMultipart()
		mbType.field("operations", upOpsJSON(t, map[string]interface{}{
			"query":     `mutation TypeMismatch($f: Int) { publish(file: $f) }`,
			"variables": map[string]interface{}{"f": nil},
		}))
		mbType.field("map", `{"u":["variables.f"]}`)
		mbType.formFile("u", "x.txt", []byte("x"))
		recType := upServe(hType, nil, upRequest(t, "/graphql", mbType.body(), mbType.contentType()))
		c.Check(recType.Code == http.StatusOK, "H2c type mismatch is a GraphQL-layer error, got %d", recType.Code)
		c.Check(len(upDecodeErrors(t, recType.Body.Bytes())) > 0, "H2c engine type check must reject Upload for Int position: %s", recType.Body.String())

		// H3: concurrent requests on one Handler sharing one TempDir are
		// isolated; the handler only removes its own random spool files and
		// never touches pre-existing entries.
		isoDir := t.TempDir()
		sentinel := []byte("sentinel-content-must-survive")
		if err := os.WriteFile(filepath.Join(isoDir, "KEEP-ME-sentinel.txt"), sentinel, 0o644); err != nil {
			t.Fatal(err)
		}
		isoCalls := atomic.Int64{}
		hIso := upHandler(t, isoDir, nil, func(p graphql.ResolveParams) (interface{}, error) {
			isoCalls.Add(1)
			u := p.Args["file"].(*handler.Upload)
			data, err := upReadAll(u)
			if err != nil {
				return nil, err
			}
			return string(data), nil
		}, nil)

		const nReq = 16
		var wg sync.WaitGroup
		var resultsMu sync.Mutex
		results := make([]string, 0, nReq)
		failures := make([]string, 0)
		for i := 0; i < nReq; i++ {
			wg.Add(1)
			go func(i int) {
				defer wg.Done()
				marker := fmt.Sprintf("ISOLATION-%02d-MARKER", i)
				content := append([]byte(marker), bytes.Repeat([]byte("z"), 400+i)...)
				mb := newUpMultipart()
				mb.formFile("f", fmt.Sprintf("req-%d.bin", i), content)
				ops := map[string]interface{}{
					"query":     `mutation Iso($file: Upload) { publish(file: $file) }`,
					"variables": map[string]interface{}{"file": nil},
				}
				mb.field("operations", upOpsJSON(t, ops))
				mb.field("map", `{"f":["variables.file"]}`)
				rec := upServe(hIso, nil, upRequest(t, "/graphql", mb.body(), mb.contentType()))
				resultsMu.Lock()
				defer resultsMu.Unlock()
				if rec.Code != http.StatusOK || !strings.Contains(rec.Body.String(), marker) {
					failures = append(failures, fmt.Sprintf("req %d code=%d body=%.200s", i, rec.Code, rec.Body.String()))
					return
				}
				results = append(results, marker)
			}(i)
		}
		wg.Wait()
		c.Check(len(failures) == 0, "H3 concurrent requests all succeeded: %v", failures)
		c.Check(len(results) == nReq, "H3 collected %d/%d distinct responses", len(results), nReq)
		c.Check(isoCalls.Load() == int64(nReq), "H3 resolver called once per request: %d", isoCalls.Load())
		entries, err := os.ReadDir(isoDir)
		if err != nil {
			t.Fatal(err)
		}
		c.Check(len(entries) == 1 && entries[0].Name() == "KEEP-ME-sentinel.txt",
			"H3 TempDir must contain only the pre-existing sentinel, got %v", func() []string {
				names := make([]string, 0, len(entries))
				for _, e := range entries {
					names = append(names, e.Name())
				}
				return names
			}())
		sentinelBack, err := os.ReadFile(filepath.Join(isoDir, "KEEP-ME-sentinel.txt"))
		c.Check(err == nil && bytes.Equal(sentinelBack, sentinel), "H3 unrelated TempDir content untouched")

		// H4: with Uploads enabled, JSON / urlencoded / GET keep the legacy
		// request path and behavior.
		legacySchema, err := graphql.NewSchema(graphql.SchemaConfig{
			Query: graphql.NewObject(graphql.ObjectConfig{Name: "Query", Fields: graphql.Fields{
				"plus": &graphql.Field{
					Type: graphql.Int,
					Args: graphql.FieldConfigArgument{
						"x": &graphql.ArgumentConfig{Type: graphql.NewNonNull(graphql.Int)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						return p.Args["x"].(int) + 1, nil
					},
				},
			}}),
		})
		if err != nil {
			t.Fatal(err)
		}
		hLegacy := handler.New(&handler.Config{Schema: &legacySchema, Pretty: false, Uploads: &handler.UploadConfig{TempDir: dir}})
		legacyQuery := `query Q($x:Int!){ plus(x:$x) }`

		jsonBody, _ := json.Marshal(map[string]interface{}{"query": legacyQuery, "variables": map[string]int{"x": 41}})
		reqJSON := httptest.NewRequest(http.MethodPost, "/graphql", bytes.NewReader(jsonBody))
		reqJSON.Header.Set("Content-Type", "application/json")
		recJSON := upServe(hLegacy, nil, reqJSON)
		c.Check(recJSON.Code == http.StatusOK && strings.Contains(recJSON.Body.String(), `"plus":42`),
			"H4 JSON transport unchanged with Uploads enabled: %d %s", recJSON.Code, recJSON.Body.String())

		form := url.Values{}
		form.Set("query", legacyQuery)
		form.Set("variables", `{"x":41}`)
		reqForm := httptest.NewRequest(http.MethodPost, "/graphql", strings.NewReader(form.Encode()))
		reqForm.Header.Set("Content-Type", "application/x-www-form-urlencoded")
		recURLEnc := upServe(hLegacy, nil, reqForm)
		c.Check(recURLEnc.Code == http.StatusOK && strings.Contains(recURLEnc.Body.String(), `"plus":42`),
			"H4 urlencoded transport unchanged: %d %s", recURLEnc.Code, recURLEnc.Body.String())

		reqGet := httptest.NewRequest(http.MethodGet, "/graphql?"+form.Encode(), nil)
		recGet := upServe(hLegacy, nil, reqGet)
		c.Check(recGet.Code == http.StatusOK && strings.Contains(recGet.Body.String(), `"plus":42`),
			"H4 GET transport unchanged: %d %s", recGet.Code, recGet.Body.String())

		// H5: with Uploads NOT configured, multipart keeps the historical
		// behavior (empty query -> GraphQL errors, no upload execution).
		hOff := handler.New(&handler.Config{Schema: &legacySchema, Pretty: false})
		mbOff := newUpMultipart()
		mbOff.field("operations", `{"query":"whatever"}`).field("map", `{}`).formFile("f", "x.txt", []byte("x"))
		recOff := upServe(hOff, nil, upRequest(t, "/graphql", mbOff.body(), mbOff.contentType()))
		c.Check(recOff.Code == http.StatusOK && strings.Contains(recOff.Body.String(), `"errors"`),
			"H5 disabled Uploads preserves legacy multipart behavior: %d %s", recOff.Code, recOff.Body.String())
	})
}
