package nosurf_test

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"

	"github.com/justinas/nosurf"
)

// ExampleCSRFHandler_EnableStreamingMultipartToken shows the intended
// workflow for an attachment-submission page: nosurf scans the multipart
// body for the CSRF token with bounded memory/temp-file usage and replays
// the untouched original stream, so the application handler drives the
// standard library's MultipartReader and streams the uploaded file to a
// temporary file instead of buffering the whole upload in memory.
//
// The token field is placed AFTER the file part to demonstrate that the
// scan does not require the token to be the first field and that the
// original boundary and file bytes are preserved for the handler.
func ExampleCSRFHandler_EnableStreamingMultipartToken() {
	// Directory for the application's streamed uploads (and for nosurf's
	// bounded scan spool files).
	workDir, err := os.MkdirTemp("", "nosurf-upload-example-")
	if err != nil {
		panic(err)
	}
	defer os.RemoveAll(workDir)

	uploadHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodGet {
			// The form page would render nosurf.Token(r) into a hidden
			// field or a meta tag; here we echo it for the example client.
			fmt.Fprint(w, nosurf.Token(r))
			return
		}

		// Stream the request body with the standard MultipartReader.
		// r.Body is the exact original byte stream after nosurf's scan.
		reader, err := r.MultipartReader()
		if err != nil {
			http.Error(w, "multipart reader: "+err.Error(), http.StatusBadRequest)
			return
		}

		var uploadedName string
		var uploadedBytes int64
		tokenSeen := false

		for {
			part, err := reader.NextPart()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				http.Error(w, "next part: "+err.Error(), http.StatusBadRequest)
				return
			}

			switch {
			case part.FileName() != "":
				// Stream the file part straight to a temp file.
				f, err := os.CreateTemp(workDir, "upload-*")
				if err != nil {
					http.Error(w, "temp file: "+err.Error(), http.StatusInternalServerError)
					return
				}
				n, err := io.Copy(f, part)
				_ = f.Close()
				if err != nil {
					http.Error(w, "streaming file: "+err.Error(), http.StatusBadRequest)
					return
				}
				uploadedName = part.FileName()
				uploadedBytes = n
			case part.FormName() == nosurf.FormFieldName:
				value, err := io.ReadAll(io.LimitReader(part, 4096))
				if err != nil {
					http.Error(w, "reading token: "+err.Error(), http.StatusBadRequest)
					return
				}
				tokenSeen = len(value) > 0
			}
			_ = part.Close()
		}

		fmt.Fprintf(w, "uploaded=%s bytes=%d token_present=%v\n",
			uploadedName, uploadedBytes, tokenSeen)
	})

	csrf := nosurf.New(uploadHandler)
	// Explicitly opt into bounded streaming multipart token extraction.
	csrf.EnableStreamingMultipartToken(nosurf.MultipartTokenLimits{
		TempDir:        workDir,
		MaxMemoryBytes: 4096, // force the scan spool into its temp-file tier
	})

	// 1. Obtain the CSRF cookie and the masked token (normally from the
	//    rendered form page). httptest.NewRecorder keeps the example
	//    self-contained without binding a TCP port.
	tokenRec := httptest.NewRecorder()
	tokenReq := httptest.NewRequest(http.MethodGet, "http://example.com/form", nil)
	csrf.ServeHTTP(tokenRec, tokenReq)

	cookie := tokenRec.Result().Cookies()[0]
	token := strings.TrimSpace(tokenRec.Body.String())

	// 2. Encode a REAL multipart upload: an 8 KiB file first, then the
	//    CSRF token field after it.
	var body bytes.Buffer
	writer := multipart.NewWriter(&body)

	filePart, err := writer.CreateFormFile("attachment", "report.txt")
	if err != nil {
		panic(err)
	}
	if _, err := filePart.Write(bytes.Repeat([]byte("abcdefgh"), 1024)); err != nil {
		panic(err)
	}
	if err := writer.WriteField(nosurf.FormFieldName, token); err != nil {
		panic(err)
	}
	if err := writer.Close(); err != nil {
		panic(err)
	}

	// 3. Submit the upload through the CSRF middleware.
	postRec := httptest.NewRecorder()
	postReq := httptest.NewRequest(http.MethodPost, "http://example.com/upload", &body)
	postReq.Header.Set("Content-Type", writer.FormDataContentType())
	postReq.Header.Set("Referer", "https://example.com/form")
	postReq.AddCookie(cookie)

	csrf.ServeHTTP(postRec, postReq)

	fmt.Println(postRec.Code)
	fmt.Print(strings.TrimSpace(postRec.Body.String()))
	// Output:
	// 200
	// uploaded=report.txt bytes=8192 token_present=true
}
