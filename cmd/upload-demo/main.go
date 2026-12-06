// Command upload-demo exercises the graphql-go/handler multipart upload entry
// point end to end through the production Handler API (httptest request and
// recorder, no separate bypass handler).
//
// It sends one file mapped to two variable positions, lets the schema resolver
// open both references from the start and compare their bytes, and then checks
// that after the request returns the Upload handles are invalidated with
// handler.ErrUploadClosed and the per-request temp directory is empty.
//
// The command exits non-zero if any contract check fails.
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http/httptest"
	"os"
	"strings"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
)

const demoQuery = `mutation DemoUpload($cover: Upload, $copies: [Upload]) {
	demoUpload(cover: $cover, copies: $copies)
}`

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "upload-demo: FAILED: %v\n", err)
		os.Exit(1)
	}
	fmt.Println("upload-demo: OK")
}

func run() error {
	tempDir, err := os.MkdirTemp("", "upload-demo-*")
	if err != nil {
		return fmt.Errorf("create temp dir: %w", err)
	}
	// The handler only removes files it created; remove the demo directory
	// itself after the reclamation checks below.
	defer os.RemoveAll(tempDir)

	payload := []byte("upload-demo shared attachment content - read at both references from byte zero.\n")
	var captured *handler.Upload

	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Mutation: graphql.NewObject(graphql.ObjectConfig{
			Name: "Mutation",
			Fields: graphql.Fields{
				"demoUpload": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						cover, ok := p.Args["cover"].(*handler.Upload)
						if !ok || cover == nil {
							return nil, errors.New("cover argument is not *handler.Upload")
						}
						copies, _ := p.Args["copies"].([]interface{})
						var second *handler.Upload
						for _, item := range copies {
							if u, ok := item.(*handler.Upload); ok && u != nil {
								second = u
							}
						}
						if second == nil {
							return nil, errors.New("copies[1] argument is not *handler.Upload")
						}
						if cover != second {
							return nil, errors.New("both mapped positions must carry the same *Upload")
						}
						captured = cover

						first, err := readFromStart(cover)
						if err != nil {
							return nil, fmt.Errorf("read cover: %w", err)
						}
						secondBytes, err := readFromStart(second)
						if err != nil {
							return nil, fmt.Errorf("read copies[1]: %w", err)
						}
						if !bytes.Equal(first, payload) || !bytes.Equal(secondBytes, payload) {
							return nil, fmt.Errorf("both references must read the original bytes from the start")
						}
						if cover.Filename != "demo-report.txt" {
							return nil, fmt.Errorf("unexpected filename metadata %q", cover.Filename)
						}
						if cover.Size != int64(len(payload)) {
							return nil, fmt.Errorf("unexpected size %d want %d", cover.Size, len(payload))
						}
						return fmt.Sprintf("received %d bytes at two references; identical reads", cover.Size), nil
					},
				},
			},
		}),
		Query: graphql.NewObject(graphql.ObjectConfig{
			Name:   "Query",
			Fields: graphql.Fields{"ok": &graphql.Field{Type: graphql.String, Resolve: func(graphql.ResolveParams) (interface{}, error) { return "ok", nil }}},
		}),
	})
	if err != nil {
		return fmt.Errorf("build schema: %w", err)
	}

	h := handler.New(&handler.Config{
		Schema:  &schema,
		Uploads: &handler.UploadConfig{TempDir: tempDir},
	})

	// Build the real multipart/form-data request with multipart.Writer.
	var body bytes.Buffer
	writer := multipart.NewWriter(&body)
	operations, err := json.Marshal(map[string]interface{}{
		"query": demoQuery,
		"variables": map[string]interface{}{
			"cover":  nil,
			"copies": []interface{}{nil, nil},
		},
	})
	if err != nil {
		return err
	}
	if err := writer.WriteField("operations", string(operations)); err != nil {
		return err
	}
	if err := writer.WriteField("map", `{"f":["variables.cover","variables.copies.1"]}`); err != nil {
		return err
	}
	part, err := writer.CreateFormFile("f", "demo-report.txt")
	if err != nil {
		return err
	}
	if _, err := part.Write(payload); err != nil {
		return err
	}
	if err := writer.Close(); err != nil {
		return err
	}

	req := httptest.NewRequest("POST", "/graphql", bytes.NewReader(body.Bytes()))
	req.Header.Set("Content-Type", writer.FormDataContentType())
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)

	if rec.Code != 200 {
		return fmt.Errorf("handler status %d: %s", rec.Code, rec.Body.String())
	}
	var result struct {
		Data   map[string]string `json:"data"`
		Errors []json.RawMessage `json:"errors"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &result); err != nil {
		return fmt.Errorf("decode response: %w (body=%s)", err, rec.Body.String())
	}
	if len(result.Errors) != 0 {
		return fmt.Errorf("graphql errors: %s", rec.Body.String())
	}
	fmt.Printf("demo response: %s\n", strings.TrimSpace(rec.Body.String()))

	// After Handler return the Upload must be invalidated.
	if captured == nil {
		return errors.New("resolver never captured the Upload")
	}
	if _, err := captured.Open(); !errors.Is(err, handler.ErrUploadClosed) {
		return fmt.Errorf("post-request Open error = %v, want errors.Is(..., handler.ErrUploadClosed)", err)
	}

	// The request's temp files must have been removed; only the demo dir
	// itself remains (we remove it via defer).
	entries, err := os.ReadDir(tempDir)
	if err != nil {
		return fmt.Errorf("read temp dir: %w", err)
	}
	if len(entries) != 0 {
		names := make([]string, 0, len(entries))
		for _, e := range entries {
			names = append(names, e.Name())
		}
		return fmt.Errorf("temp dir %s not reclaimed, leftover: %v", tempDir, names)
	}

	fmt.Printf("attachment (%d bytes, filename=%q) mapped to variables.cover and variables.copies.1\n", len(payload), "demo-report.txt")
	fmt.Println("both Open cursors read the same original bytes; post-request Open returns ErrUploadClosed; temp directory is empty")
	return nil
}

func readFromStart(u *handler.Upload) ([]byte, error) {
	rc, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	return io.ReadAll(rc)
}
