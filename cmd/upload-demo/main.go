// Command upload-demo exercises the production multipart upload entry point
// of github.com/graphql-go/handler with httptest: one uploaded file is mapped
// to two GraphQL variable positions (a scalar variable and one element of
// a list variable), the resolver reads both references independently from
// the first byte and checks the contents are identical, and after the
// request returns the Upload handles are invalid and the spool directory has
// been reclaimed. Any failure exits non-zero.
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

const payloadRepeat = "graphql-upload-demo-0123456789-"

func readUpload(u *handler.Upload) ([]byte, error) {
	r, err := u.Open()
	if err != nil {
		return nil, err
	}
	defer r.Close()
	return io.ReadAll(r)
}

func run() error {
	spoolDir, err := os.MkdirTemp("", "upload-demo-spool-")
	if err != nil {
		return fmt.Errorf("create spool dir: %w", err)
	}
	defer os.RemoveAll(spoolDir)

	payload := []byte(strings.Repeat(payloadRepeat, 4000)) // ~1.2 MB, streamed to disk

	var captured []*handler.Upload
	schema, err := graphql.NewSchema(graphql.SchemaConfig{
		Query: graphql.NewObject(graphql.ObjectConfig{
			Name: "Query",
			Fields: graphql.Fields{
				"ping": &graphql.Field{
					Type: graphql.String,
					Resolve: func(graphql.ResolveParams) (interface{}, error) {
						return "pong", nil
					},
				},
			},
		}),
		Mutation: graphql.NewObject(graphql.ObjectConfig{
			Name: "Mutation",
			Fields: graphql.Fields{
				"publish": &graphql.Field{
					Type: graphql.String,
					Args: graphql.FieldConfigArgument{
						"cover":  &graphql.ArgumentConfig{Type: handler.UploadType},
						"copies": &graphql.ArgumentConfig{Type: graphql.NewList(handler.UploadType)},
					},
					Resolve: func(p graphql.ResolveParams) (interface{}, error) {
						cover, ok := p.Args["cover"].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("cover arg is %T, want *handler.Upload", p.Args["cover"])
						}
						copies, ok := p.Args["copies"].([]interface{})
						if !ok || len(copies) != 2 {
							return nil, fmt.Errorf("copies arg is %#v", p.Args["copies"])
						}
						second, ok := copies[1].(*handler.Upload)
						if !ok {
							return nil, fmt.Errorf("copies[1] is %T, want *handler.Upload", copies[1])
						}
						captured = append(captured, cover, second)

						coverBytes, err := readUpload(cover)
						if err != nil {
							return nil, fmt.Errorf("read cover: %w", err)
						}
						secondBytes, err := readUpload(second)
						if err != nil {
							return nil, fmt.Errorf("read copies[1]: %w", err)
						}
						if !bytes.Equal(coverBytes, payload) || !bytes.Equal(secondBytes, payload) {
							return nil, errors.New("the two references did not return the original bytes")
						}
						if cover.Size != int64(len(payload)) || second.Size != int64(len(payload)) {
							return nil, fmt.Errorf("unexpected sizes cover=%d second=%d want %d", cover.Size, second.Size, len(payload))
						}
						if cover.Filename != "demo-report.txt" || second.Filename != "demo-report.txt" {
							return nil, fmt.Errorf("unexpected filenames %q %q", cover.Filename, second.Filename)
						}
						return fmt.Sprintf("cover=%d copies.1=%d identical=true", len(coverBytes), len(secondBytes)), nil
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
		Pretty:  false,
		Uploads: &handler.UploadConfig{TempDir: spoolDir},
	})

	var requestBody bytes.Buffer
	writer := multipart.NewWriter(&requestBody)

	operations := map[string]interface{}{
		"query":         `mutation Publish($cover: Upload, $copies: [Upload]) { publish(cover: $cover, copies: $copies) }`,
		"operationName": "Publish",
		"variables": map[string]interface{}{
			"cover":  nil,
			"copies": []interface{}{nil, nil},
		},
	}
	operationsJSON, err := json.Marshal(operations)
	if err != nil {
		return err
	}
	if err := writer.WriteField("operations", string(operationsJSON)); err != nil {
		return err
	}
	if err := writer.WriteField("map", `{"f":["variables.cover","variables.copies.1"]}`); err != nil {
		return err
	}
	filePart, err := writer.CreateFormFile("f", "demo-report.txt")
	if err != nil {
		return err
	}
	if _, err := filePart.Write(payload); err != nil {
		return err
	}
	if err := writer.Close(); err != nil {
		return err
	}

	req := httptest.NewRequest("POST", "/graphql", &requestBody)
	req.Header.Set("Content-Type", writer.FormDataContentType())
	recorder := httptest.NewRecorder()

	h.ServeHTTP(recorder, req)

	if recorder.Code != 200 {
		return fmt.Errorf("handler returned HTTP %d: %s", recorder.Code, recorder.Body.String())
	}
	responseBody := recorder.Body.String()
	if strings.Contains(responseBody, `"errors"`) {
		return fmt.Errorf("GraphQL response contained errors: %s", responseBody)
	}
	if !strings.Contains(responseBody, "cover=") || !strings.Contains(responseBody, "identical=true") {
		return fmt.Errorf("unexpected GraphQL response: %s", responseBody)
	}
	fmt.Printf("upload-demo GraphQL response: %s\n", strings.TrimSpace(responseBody))

	// Post-request contract: every captured Upload is invalid and no spool
	// file remains in the configured temp directory.
	if len(captured) != 2 {
		return fmt.Errorf("expected 2 captured upload references, got %d", len(captured))
	}
	for i, u := range captured {
		if _, err := u.Open(); !errors.Is(err, handler.ErrUploadClosed) {
			return fmt.Errorf("reference %d Open after request: expected ErrUploadClosed, got %v", i, err)
		}
	}
	entries, err := os.ReadDir(spoolDir)
	if err != nil {
		return fmt.Errorf("read spool dir: %w", err)
	}
	if len(entries) != 0 {
		names := make([]string, 0, len(entries))
		for _, entry := range entries {
			names = append(names, entry.Name())
		}
		return fmt.Errorf("spool directory was not reclaimed, remaining entries: %s", strings.Join(names, ", "))
	}

	fmt.Printf("UPLOAD_DEMO_OK bytes=%d mapped_one_file_to_two_variables=true post_request_open=ErrUploadClosed temp_dir_empty=true dir=%s\n", len(payload), spoolDir)
	return nil
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintf(os.Stderr, "upload-demo failed: %v\n", err)
		os.Exit(1)
	}
}
