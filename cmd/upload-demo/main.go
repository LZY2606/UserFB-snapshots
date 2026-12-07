// Command upload-demo exercises the handler's multipart upload entry point
// end to end through the production Handler API (httptest request/recorder,
// no bypass handler). One attachment is mapped to two variables; the
// resolver reads both from offset zero and verifies identical bytes. After
// the request returns the demo proves the Upload handles are invalid and
// the per-request temporary file has been reclaimed.
package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "upload-demo FAILED: %v\n", err)
		os.Exit(1)
	}
	fmt.Println("upload-demo OK: attachment reached two variables, identical bytes read from start, handles closed and temp dir reclaimed")
}

func run() error {
	tempDir, err := os.MkdirTemp("", "upload-demo-*")
	if err != nil {
		return fmt.Errorf("create temp dir: %w", err)
	}
	defer os.RemoveAll(tempDir)

	payload := bytes.Repeat([]byte("demo-attachment-0123456789"), 8) // 240 bytes

	var captured *handler.Upload
	var heldReader io.ReadCloser

	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Query: graphql.NewObject(graphql.ObjectConfig{
			Name: "Query",
			Fields: graphql.Fields{
				"ping": &graphql.Field{Type: graphql.Int, Resolve: func(graphql.ResolveParams) (interface{}, error) {
					return 1, nil
				}},
			},
		}),
		Mutation: graphql.NewObject(graphql.ObjectConfig{
			Name: "Mutation",
			Fields: graphql.Fields{
				"duplicate": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"a": &graphql.ArgumentConfig{Type: handler.UploadType},
						"b": &graphql.ArgumentConfig{Type: handler.UploadType},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						upA, okA := p.Args["a"].(*handler.Upload)
						upB, okB := p.Args["b"].(*handler.Upload)
						if !okA || !okB {
							return nil, fmt.Errorf("arguments are not *handler.Upload: a=%T b=%T", p.Args["a"], p.Args["b"])
						}
						if upA != upB {
							return nil, errors.New("the same file must inject the same *Upload into both targets")
						}
						captured = upA
						if upA.Size != int64(len(payload)) {
							return nil, fmt.Errorf("Size = %d, want %d", upA.Size, len(payload))
						}
						if upA.Filename != "demo.bin" || upA.ContentType != "application/octet-stream" {
							return nil, fmt.Errorf("metadata mismatch: filename=%q contentType=%q", upA.Filename, upA.ContentType)
						}

						readAll := func(up *handler.Upload) ([]byte, error) {
							rc, err := up.Open()
							if err != nil {
								return nil, err
							}
							defer rc.Close()
							return io.ReadAll(rc)
						}

						dataA, err := readAll(upA)
						if err != nil {
							return nil, fmt.Errorf("read a: %w", err)
						}
						dataB, err := readAll(upB)
						if err != nil {
							return nil, fmt.Errorf("read b: %w", err)
						}
						if !bytes.Equal(dataA, payload) || !bytes.Equal(dataB, payload) {
							return nil, errors.New("one or both variables did not read the original attachment bytes from the start")
						}

						// Keep one cursor open across the request boundary so
						// the demo can verify teardown closes it.
						heldReader, err = upA.Open()
						if err != nil {
							return nil, fmt.Errorf("open held reader: %w", err)
						}

						return fmt.Sprintf("verified %d bytes; both variables read identical content", len(payload)), nil
					},
				},
			},
		}),
	})
	if err != nil {
		return fmt.Errorf("build schema: %w", err)
	}

	h := handler.New(&handler.Config{
		Schema:  &schema,
		Uploads: &handler.UploadConfig{TempDir: tempDir},
	})

	// Build a real multipart/form-data request with multipart.Writer.
	var requestBody bytes.Buffer
	mw := multipart.NewWriter(&requestBody)
	operations := map[string]interface{}{
		"query": `mutation Duplicate($a: Upload, $b: Upload) { duplicate(a: $a, b: $b) }`,
		"variables": map[string]interface{}{
			"a": nil,
			"b": nil,
		},
	}
	operationsJSON, err := json.Marshal(operations)
	if err != nil {
		return fmt.Errorf("marshal operations: %w", err)
	}
	if err := mw.WriteField("operations", string(operationsJSON)); err != nil {
		return fmt.Errorf("write operations field: %w", err)
	}
	if err := mw.WriteField("map", `{"f":["variables.a","variables.b"]}`); err != nil {
		return fmt.Errorf("write map field: %w", err)
	}
	part, err := mw.CreateFormFile("f", "demo.bin")
	if err != nil {
		return fmt.Errorf("create file part: %w", err)
	}
	if _, err := part.Write(payload); err != nil {
		return fmt.Errorf("write file content: %w", err)
	}
	if err := mw.Close(); err != nil {
		return fmt.Errorf("close multipart writer: %w", err)
	}

	req := httptest.NewRequest(http.MethodPost, "/graphql", &requestBody)
	req.Header.Set("Content-Type", mw.FormDataContentType())
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)

	if rec.Code != http.StatusOK {
		return fmt.Errorf("handler status = %d, body = %s", rec.Code, rec.Body.String())
	}
	responseBody := rec.Body.String()
	expectedSummary := fmt.Sprintf("verified %d bytes", len(payload))
	if !strings.Contains(responseBody, expectedSummary) || strings.Contains(responseBody, `"errors"`) {
		return fmt.Errorf("unexpected GraphQL response: %s", responseBody)
	}
	fmt.Printf("request response: %s\n", strings.TrimSpace(responseBody))

	// After Handler return the Upload must be unusable.
	if captured == nil {
		return errors.New("resolver never captured the Upload")
	}
	if _, err := captured.Open(); !errors.Is(err, handler.ErrUploadClosed) {
		return fmt.Errorf("post-request Open error = %v, want errors.Is ErrUploadClosed", err)
	}
	if heldReader != nil {
		if _, err := heldReader.Read(make([]byte, 1)); !errors.Is(err, handler.ErrUploadClosed) {
			return fmt.Errorf("post-request held Read error = %v, want ErrUploadClosed", err)
		}
		if err := heldReader.Close(); err != nil {
			return fmt.Errorf("held reader Close: %w", err)
		}
		if err := heldReader.Close(); err != nil {
			return fmt.Errorf("double Close must be safe, got %v", err)
		}
	} else {
		return errors.New("resolver did not leave a held reader")
	}

	// The handler must have deleted the random temp file it created; the
	// demo's TempDir therefore contains no entries.
	entries, err := os.ReadDir(tempDir)
	if err != nil {
		return fmt.Errorf("read temp dir after request: %w", err)
	}
	if len(entries) != 0 {
		names := make([]string, 0, len(entries))
		for _, entry := range entries {
			names = append(names, filepath.Join(tempDir, entry.Name()))
		}
		return fmt.Errorf("temp dir was not reclaimed, leftover: %v", names)
	}

	fmt.Printf("post-request checks passed: Open/Read -> %v; TempDir %s is empty\n", handler.ErrUploadClosed, tempDir)
	return nil
}
