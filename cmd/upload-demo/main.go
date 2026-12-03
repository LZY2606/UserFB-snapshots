// Command upload-demo demonstrates the handler's multipart upload entry
// point: one file part is mapped to two variables (a scalar slot and a list
// slot), the resolver reads both references from the beginning and verifies
// identical bytes, and after the request returns the Upload handles are
// invalidated and the staged temporary file has been reclaimed.
//
// It uses only the standard library, the bundled graphql engine and the
// production handler APIs (httptest in-process request/recorder). It exits
// non-zero on any failed expectation.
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

	"github.com/graphql-go/graphql"
	"github.com/graphql-go/handler"
)

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "upload-demo: FAIL: %v\n", err)
		os.Exit(1)
	}
	fmt.Println("upload-demo: OK")
}

func run() error {
	// A real existing temp directory for the handler's staged files. The
	// handler removes its own files; we remove the directory itself at exit.
	tempDir, err := os.MkdirTemp("", "graphql-upload-demo-*")
	if err != nil {
		return fmt.Errorf("create temp dir: %w", err)
	}
	defer os.RemoveAll(tempDir)

	var captured *handler.Upload

	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Query: graphql.NewObject(graphql.ObjectConfig{
			Name: "Query",
			Fields: graphql.Fields{
				"ping": &graphql.Field{
					Type: graphql.Int,
					Resolve: func(graphql.ResolveParams) (interface{}, error) {
						return 42, nil
					},
				},
			},
		}),
		Mutation: graphql.NewObject(graphql.ObjectConfig{
			Name: "Mutation",
			Fields: graphql.Fields{
				"uploadPair": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						cover, ok := p.Args["cover"].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("cover argument has type %T", p.Args["cover"])
						}
						copies, ok := p.Args["copies"].([]interface{})
						if !ok || len(copies) != 2 {
							return nil, fmt.Errorf("copies argument has shape %#v", p.Args["copies"])
						}
						second, ok := copies[1].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("copies[1] has type %T", copies[1])
						}

						captured = cover

						// Each reference opens an independent cursor at offset 0.
						first, err := readAllFrom(cover)
						if err != nil {
							return nil, fmt.Errorf("read cover: %w", err)
						}
						secondBytes, err := readAllFrom(second)
						if err != nil {
							return nil, fmt.Errorf("read copies[1]: %w", err)
						}
						if !bytes.Equal(first, secondBytes) {
							return nil, errors.New("the two mapped references read different content")
						}
						if cover.Size != int64(len(first)) || second.Size != int64(len(secondBytes)) {
							return nil, fmt.Errorf("Size metadata mismatch: cover=%d copy=%d bytes=%d",
								cover.Size, second.Size, len(first))
						}
						fmt.Printf("upload-demo: resolver read %d bytes from both references; "+
							"filename=%q contentType=%q size=%d\n",
							len(first), cover.Filename, cover.ContentType, cover.Size)
						return string(first), nil
					},
				},
			},
		}),
		Types: []graphql.Type{handler.UploadType},
	})
	if err != nil {
		return fmt.Errorf("build schema: %w", err)
	}

	h := handler.New(&handler.Config{
		Schema:  &schema,
		Uploads: &handler.UploadConfig{TempDir: tempDir},
	})

	// Deterministic payload large enough to make cursor behavior meaningful.
	payload := bytes.Repeat([]byte("demo-upload-payload-0123456789-"), 64)

	var body bytes.Buffer
	writer := multipart.NewWriter(&body)

	operations := map[string]interface{}{
		"query": `mutation UploadPair($cover: Upload, $copies: [Upload]) {
			uploadPair(cover: $cover, copies: $copies)
		}`,
		"variables": map[string]interface{}{
			"cover":  nil,
			"copies": []interface{}{nil, nil},
		},
	}
	operationsJSON, err := json.Marshal(operations)
	if err != nil {
		return fmt.Errorf("marshal operations: %w", err)
	}
	if err := writer.WriteField("operations", string(operationsJSON)); err != nil {
		return fmt.Errorf("write operations field: %w", err)
	}
	// One file segment "f" is assigned to both variable paths.
	if err := writer.WriteField("map", `{"f":["variables.cover","variables.copies.1"]}`); err != nil {
		return fmt.Errorf("write map field: %w", err)
	}
	part, err := writer.CreateFormFile("f", "demo-client-filename.txt")
	if err != nil {
		return fmt.Errorf("create file part: %w", err)
	}
	if _, err := part.Write(payload); err != nil {
		return fmt.Errorf("write file payload: %w", err)
	}
	if err := writer.Close(); err != nil {
		return fmt.Errorf("close multipart writer: %w", err)
	}

	req := httptest.NewRequest("POST", "/graphql", &body)
	req.Header.Set("Content-Type", writer.FormDataContentType())
	rec := httptest.NewRecorder()

	// Production entry point, exactly like a real net/http server would call.
	h.ServeHTTP(rec, req)

	if rec.Code != 200 {
		return fmt.Errorf("unexpected status %d: %s", rec.Code, rec.Body.String())
	}

	var response struct {
		Data struct {
			UploadPair string `json:"uploadPair"`
		} `json:"data"`
		Errors []json.RawMessage `json:"errors"`
	}
	if err := json.Unmarshal(rec.Body.Bytes(), &response); err != nil {
		return fmt.Errorf("decode response %q: %w", rec.Body.String(), err)
	}
	if len(response.Errors) != 0 {
		return fmt.Errorf("GraphQL returned errors: %s", rec.Body.String())
	}
	if response.Data.UploadPair != string(payload) {
		return fmt.Errorf("resolver echo mismatch: got %d bytes, want %d",
			len(response.Data.UploadPair), len(payload))
	}
	fmt.Printf("upload-demo: HTTP 200 response echoed %d bytes through two variables\n", len(payload))

	// After Handler return the Upload must be invalidated.
	if captured == nil {
		return errors.New("resolver never captured the Upload")
	}
	if _, err := captured.Open(); !errors.Is(err, handler.ErrUploadClosed) {
		return fmt.Errorf("post-request Open error = %v, want errors.Is(ErrUploadClosed)", err)
	}
	fmt.Println("upload-demo: post-request Open returns ErrUploadClosed")

	// The handler must have removed the staged temporary file(s); the temp
	// directory itself is ours to remove via defer.
	entries, err := os.ReadDir(tempDir)
	if err != nil {
		return fmt.Errorf("read temp dir after request: %w", err)
	}
	if len(entries) != 0 {
		names := make([]string, 0, len(entries))
		for _, e := range entries {
			names = append(names, e.Name())
		}
		return fmt.Errorf("temporary directory not reclaimed, remaining entries: %v", names)
	}
	fmt.Printf("upload-demo: temp directory %s is empty (staged files removed)\n", tempDir)

	// Sanity: the handler still serves the ordinary JSON path after uploads.
	jsonBody, _ := json.Marshal(map[string]interface{}{"query": "{ ping }"})
	jsonReq := httptest.NewRequest("POST", "/graphql", bytes.NewReader(jsonBody))
	jsonReq.Header.Set("Content-Type", "application/json")
	jsonRec := httptest.NewRecorder()
	h.ServeHTTP(jsonRec, jsonReq)
	if jsonRec.Code != 200 || !bytes.Contains(jsonRec.Body.Bytes(), []byte(`"ping":42`)) {
		return fmt.Errorf("JSON path regression: code=%d body=%s", jsonRec.Code, jsonRec.Body.String())
	}
	return nil
}

func readAllFrom(u *handler.Upload) ([]byte, error) {
	rc, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	return io.ReadAll(rc)
}
