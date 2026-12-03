package nosurf

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
)

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

// mpUpload is a fully encoded multipart/form-data request body with a file
// part and the CSRF token field placed AFTER the file.
type mpUpload struct {
	body        []byte
	contentType string
	boundary    string

	fileName    string
	fileContent []byte
}

// mpBuildTokenAfterFile encodes a multipart body containing one file part
// (with fileSize deterministic bytes) followed by the csrf_token field
// and any extra fields.
func mpBuildTokenAfterFile(t *testing.T, token string, fileSize int, extra ...[2]string) *mpUpload {
	t.Helper()

	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)

	fw, err := mw.CreateFormFile("attachment", "report.txt")
	if err != nil {
		t.Fatalf("CreateFormFile: %v", err)
	}
	fileContent := make([]byte, fileSize)
	for i := range fileContent {
		fileContent[i] = byte("0123456789ABCDEF"[i%16])
	}
	if _, err := fw.Write(fileContent); err != nil {
		t.Fatalf("writing file part: %v", err)
	}

	if err := mw.WriteField(FormFieldName, token); err != nil {
		t.Fatalf("WriteField token: %v", err)
	}
	for _, kv := range extra {
		if err := mw.WriteField(kv[0], kv[1]); err != nil {
			t.Fatalf("WriteField %q: %v", kv[0], err)
		}
	}

	if err := mw.Close(); err != nil {
		t.Fatalf("mw.Close: %v", err)
	}

	return &mpUpload{
		body:        buf.Bytes(),
		contentType: mw.FormDataContentType(),
		boundary:    mw.Boundary(),
		fileName:    "report.txt",
		fileContent: fileContent,
	}
}

// mpFailureCapture records how the failure handler was invoked.
type mpFailureCapture struct {
	failureCalls      int32
	successCalls      int32
	reason            error
	failureDirEntries []string
}

func (c *mpFailureCapture) failureHandler(spoolDir string) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		atomic.AddInt32(&c.failureCalls, 1)
		c.reason = Reason(r)
		if spoolDir != "" {
			if entries, err := os.ReadDir(spoolDir); err == nil {
				for _, e := range entries {
					c.failureDirEntries = append(c.failureDirEntries, e.Name())
				}
			}
		}
		w.WriteHeader(FailureCode)
	})
}

// mpNewTestHandler builds a CSRFHandler with streaming multipart mode
// enabled. The POST branch is delegated to postFn; GET echoes the masked
// token so tests can mint a cookie/token pair through the handler itself
// (no network listener is needed).
func mpNewTestHandler(t *testing.T, limits MultipartTokenLimits, postFn func(w http.ResponseWriter, r *http.Request)) (*CSRFHandler, *mpFailureCapture) {
	t.Helper()

	capture := &mpFailureCapture{}
	h := New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodGet {
			fmt.Fprint(w, Token(r))
			return
		}
		atomic.AddInt32(&capture.successCalls, 1)
		postFn(w, r)
	}))
	h.SetFailureHandler(capture.failureHandler(limits.TempDir))
	h.EnableStreamingMultipartToken(limits)
	return h, capture
}

// mpIssueToken performs a GET through h and returns the CSRF cookie and the
// masked token value to send in a POST.
func mpIssueToken(t *testing.T, h *CSRFHandler) (*http.Cookie, string) {
	t.Helper()

	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, "http://example.com/form", nil)
	h.ServeHTTP(rec, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("token-issuing GET returned %d: %s", rec.Code, rec.Body.String())
	}
	cookie := getRespCookie(rec.Result(), CookieName)
	if cookie == nil {
		t.Fatal("CSRF cookie was not issued")
	}
	token := bytes.TrimSpace(rec.Body.Bytes())
	if len(token) == 0 {
		t.Fatal("masked token was not echoed by the GET handler")
	}
	return cookie, string(token)
}

func mpNewPOSTRequest(body io.Reader, contentType string, cookie *http.Cookie, headerToken string) *http.Request {
	req := httptest.NewRequest(http.MethodPost, "http://example.com/upload", body)
	req.Header.Set("Content-Type", contentType)
	// Default isTLS func assumes HTTPS; a matching Referer passes the
	// unchanged same-origin check.
	req.Header.Set("Referer", "https://example.com/form")
	if cookie != nil {
		req.AddCookie(cookie)
	}
	if headerToken != "" {
		req.Header.Set(HeaderName, headerToken)
	}
	return req
}

func mpServe(t *testing.T, h *CSRFHandler, req *http.Request) *httptest.ResponseRecorder {
	t.Helper()
	rec := httptest.NewRecorder()
	h.ServeHTTP(rec, req)
	return rec
}

func mpAssertDirEmpty(t *testing.T, dir string) {
	t.Helper()
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("reading temp dir %s: %v", dir, err)
	}
	if len(entries) != 0 {
		names := make([]string, 0, len(entries))
		for _, e := range entries {
			names = append(names, e.Name())
		}
		t.Errorf("spool directory %s is not empty after the request; leftover files: %v", dir, names)
	}
}

func mpMkdir(t *testing.T, name string) string {
	t.Helper()
	dir := filepath.Join(t.TempDir(), name)
	if err := os.MkdirAll(dir, 0755); err != nil {
		t.Fatalf("MkdirAll %s: %v", dir, err)
	}
	return dir
}

// mpCountingReader counts bytes passing through it.
type mpCountingReader struct {
	r     io.Reader
	bytes int64
}

func (c *mpCountingReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.bytes += int64(n)
	return n, err
}

// mpShortReadReader caps every Read to at most maxN bytes, forcing the
// multipart parser and the replay consumer to tolerate short reads.
type mpShortReadReader struct {
	r    io.Reader
	maxN int
}

func (s *mpShortReadReader) Read(p []byte) (int, error) {
	if len(p) > s.maxN {
		p = p[:s.maxN]
	}
	return s.r.Read(p)
}

// mpFailAfterReader serves exactly after bytes from data and then returns
// err, simulating a canceled/broken request body mid-stream.
type mpFailAfterReader struct {
	data  []byte
	pos   int
	after int
	err   error
}

func (f *mpFailAfterReader) Read(p []byte) (int, error) {
	if f.pos >= f.after {
		return 0, f.err
	}
	end := f.pos + len(p)
	if end > f.after {
		end = f.after
	}
	n := copy(p, f.data[f.pos:end])
	f.pos += n
	if f.pos == f.after {
		return n, f.err
	}
	return n, nil
}

// mpParsedUpload is the result of streaming a multipart body with the
// standard MultipartReader inside the success handler.
type mpParsedUpload struct {
	Order       []string
	FileName    string
	FileSize    int64
	FileSHA256  string
	TokenValue  string
	Fields      map[string]string
	AppTempFile string
}

// mpStreamLikeApp mimics the application handler: it drives
// r.MultipartReader(), streams the file part into a temporary file in appDir
// (hashing it), and reads the text fields.
func mpStreamLikeApp(t *testing.T, r *http.Request, appDir string) mpParsedUpload {
	t.Helper()

	mr, err := r.MultipartReader()
	if err != nil {
		t.Fatalf("r.MultipartReader(): %v", err)
	}

	got := mpParsedUpload{Fields: map[string]string{}}
	for {
		part, err := mr.NextPart()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			t.Fatalf("MultipartReader.NextPart(): %v", err)
		}

		name := part.FormName()
		got.Order = append(got.Order, name)

		if part.FileName() != "" {
			got.FileName = part.FileName()
			f, err := os.CreateTemp(appDir, "app-upload-*.bin")
			if err != nil {
				t.Fatalf("CreateTemp app upload: %v", err)
			}
			got.AppTempFile = f.Name()

			h := sha256.New()
			n, err := io.Copy(io.MultiWriter(f, h), part)
			if cerr := f.Close(); cerr != nil && err == nil {
				err = cerr
			}
			if err != nil {
				t.Fatalf("streaming file part to temp file: %v", err)
			}
			got.FileSize = n
			got.FileSHA256 = hex.EncodeToString(h.Sum(nil))
		} else {
			value, err := io.ReadAll(io.LimitReader(part, 1<<20))
			if err != nil {
				t.Fatalf("reading field %q: %v", name, err)
			}
			got.Fields[name] = string(value)
			if name == FormFieldName {
				got.TokenValue = string(value)
			}
		}
		_ = part.Close()
	}
	return got
}

func mpSHA256(data []byte) string {
	sum := sha256.Sum256(data)
	return hex.EncodeToString(sum[:])
}

func mpDefaultLimits(spoolDir string) MultipartTokenLimits {
	return MultipartTokenLimits{
		TempDir:            spoolDir,
		MaxMemoryBytes:     64, // force the spill tier for anything non-trivial
		MaxTempFileBytes:   1 << 20,
		MaxScanBytes:       1 << 20,
		MaxTokenValueBytes: 4 << 10,
	}
}

// ---------------------------------------------------------------------------
// Required behavior tests
// ---------------------------------------------------------------------------

// The token field appears AFTER the first file part. Verification succeeds
// and the application handler streams the complete upload through a real
// MultipartReader, with the file bytes intact and the token found in the
// right position.
func TestStreamingMultipartTokenAfterFile(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	var parsed mpParsedUpload
	var contentLength int64
	var spoolEntriesDuringHandler int

	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		contentLength = r.ContentLength
		if entries, err := os.ReadDir(spoolDir); err == nil {
			spoolEntriesDuringHandler = len(entries)
		}
		parsed = mpStreamLikeApp(t, r, appDir)
		w.WriteHeader(http.StatusOK)
		_, _ = io.WriteString(w, "uploaded")
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 64*1024, [2]string{"description", "hello"})

	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d (body %q); failure reason: %v",
			rec.Code, rec.Body.String(), capture.reason)
	}
	if atomic.LoadInt32(&capture.failureCalls) != 0 {
		t.Fatalf("failure handler was called; reason: %v", capture.reason)
	}
	if atomic.LoadInt32(&capture.successCalls) != 1 {
		t.Fatalf("success handler should have been called exactly once")
	}

	if contentLength != int64(len(upload.body)) {
		t.Errorf("ContentLength changed: got %d, want %d", contentLength, len(upload.body))
	}
	if parsed.FileName != upload.fileName {
		t.Errorf("file name: got %q, want %q", parsed.FileName, upload.fileName)
	}
	if parsed.FileSize != int64(len(upload.fileContent)) {
		t.Errorf("file size streamed: got %d, want %d", parsed.FileSize, len(upload.fileContent))
	}
	if parsed.FileSHA256 != mpSHA256(upload.fileContent) {
		t.Errorf("streamed file content hash mismatch")
	}
	if parsed.TokenValue != masked {
		t.Errorf("token field seen by app: got %q, want the masked token", parsed.TokenValue)
	}
	if parsed.Fields["description"] != "hello" {
		t.Errorf("extra field not parsed: %q", parsed.Fields["description"])
	}
	if len(parsed.Order) < 2 || parsed.Order[0] != "attachment" || parsed.Order[1] != FormFieldName {
		t.Errorf("expected part order [attachment csrf_token ...], got %v", parsed.Order)
	}
	if spoolEntriesDuringHandler != 1 {
		t.Errorf("expected exactly one spill file present while the handler runs, got %d", spoolEntriesDuringHandler)
	}
	if _, err := os.Stat(parsed.AppTempFile); err != nil {
		t.Errorf("application temp upload file should exist during/after handler: %v", err)
	}

	// The nosurf spool file must be removed once ServeHTTP returns.
	mpAssertDirEmpty(t, spoolDir)
}

// After a successful scan the request Body handed to the application must
// be the original complete byte stream — original boundary and all — not a
// re-encoded multipart document. This test reads r.Body raw and compares
// every byte, across both the memory and the temp-file spool tiers.
func TestStreamingMultipartReplayIsExactOriginalBytes(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")

	var rawBody []byte
	var contentLength int64
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		contentLength = r.ContentLength
		raw, err := io.ReadAll(r.Body)
		if err != nil {
			t.Errorf("reading replayed body: %v", err)
			return
		}
		rawBody = raw
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)
	// Large enough to cross the 64-byte memory tier and land in the file.
	upload := mpBuildTokenAfterFile(t, masked, 128*1024)

	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d; reason: %v", rec.Code, capture.reason)
	}
	if !bytes.Equal(rawBody, upload.body) {
		// Find the first divergence for a useful diagnostic.
		first := -1
		for i := 0; i < len(upload.body) && i < len(rawBody); i++ {
			if rawBody[i] != upload.body[i] {
				first = i
				break
			}
		}
		t.Fatalf("replayed body is not byte-identical to the original (len got %d want %d, first divergence at %d)",
			len(rawBody), len(upload.body), first)
	}
	if contentLength != int64(len(upload.body)) {
		t.Errorf("ContentLength changed: got %d, want %d", contentLength, len(upload.body))
	}
	// The original boundary string must appear verbatim in the replay.
	if !bytes.Contains(rawBody, []byte("--"+upload.boundary)) {
		t.Error("replayed body does not contain the original boundary delimiter")
	}
	mpAssertDirEmpty(t, spoolDir)
}

// A file part placed AFTER the token field is never read by the scanner
// (the scan stops at the token). It must still reach the application's
// MultipartReader through the replay tail, with intact bytes.
func TestStreamingMultipartFileAfterTokenReplayed(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	type mpFileInfo struct {
		name string
		size int64
		sha  string
	}
	var order []string
	var files []mpFileInfo
	var tokenSeen string

	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		mr, err := r.MultipartReader()
		if err != nil {
			t.Errorf("MultipartReader: %v", err)
			return
		}
		for {
			part, err := mr.NextPart()
			if errors.Is(err, io.EOF) {
				break
			}
			if err != nil {
				t.Errorf("NextPart: %v", err)
				return
			}
			order = append(order, part.FormName())

			if part.FileName() != "" {
				f, err := os.CreateTemp(appDir, "multi-upload-*.bin")
				if err != nil {
					t.Errorf("CreateTemp: %v", err)
					return
				}
				hsh := sha256.New()
				n, err := io.Copy(io.MultiWriter(f, hsh), part)
				_ = f.Close()
				if err != nil {
					t.Errorf("streaming file %q: %v", part.FileName(), err)
					return
				}
				files = append(files, mpFileInfo{
					name: part.FileName(),
					size: n,
					sha:  hex.EncodeToString(hsh.Sum(nil)),
				})
			} else if part.FormName() == FormFieldName {
				value, err := io.ReadAll(io.LimitReader(part, 4096))
				if err != nil {
					t.Errorf("reading token: %v", err)
					return
				}
				tokenSeen = string(value)
			}
			_ = part.Close()
		}
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)

	beforeContent := bytes.Repeat([]byte("before-file-0123"), 2000) // ~30 KiB
	afterContent := bytes.Repeat([]byte("after-file-4567!!"), 1000) // ~17 KiB

	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)

	fwBefore, err := mw.CreateFormFile("attachment_before", "before.bin")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := fwBefore.Write(beforeContent); err != nil {
		t.Fatal(err)
	}
	if err := mw.WriteField(FormFieldName, masked); err != nil {
		t.Fatal(err)
	}
	fwAfter, err := mw.CreateFormFile("attachment_after", "after.bin")
	if err != nil {
		t.Fatal(err)
	}
	if _, err := fwAfter.Write(afterContent); err != nil {
		t.Fatal(err)
	}
	if err := mw.WriteField("tail", "tail-value"); err != nil {
		t.Fatal(err)
	}
	if err := mw.Close(); err != nil {
		t.Fatal(err)
	}

	req := mpNewPOSTRequest(&buf, mw.FormDataContentType(), cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d; reason: %v", rec.Code, capture.reason)
	}
	wantOrder := strings.Join([]string{
		"attachment_before", FormFieldName, "attachment_after", "tail",
	}, ",")
	if got := strings.Join(order, ","); got != wantOrder {
		t.Errorf("part order: got [%s], want [%s]", got, wantOrder)
	}
	if tokenSeen != masked {
		t.Errorf("token after the first file not found: got %q", tokenSeen)
	}
	if len(files) != 2 {
		t.Fatalf("expected both file parts to be streamed, got %d (%+v)", len(files), files)
	}
	if files[0].name != "before.bin" || files[0].size != int64(len(beforeContent)) ||
		files[0].sha != mpSHA256(beforeContent) {
		t.Errorf("file before token mismatch: %+v", files[0])
	}
	// This file was after the token and never touched by the scanner.
	if files[1].name != "after.bin" || files[1].size != int64(len(afterContent)) ||
		files[1].sha != mpSHA256(afterContent) {
		t.Errorf("file after token mismatch (replay tail broken?): %+v", files[1])
	}
	mpAssertDirEmpty(t, spoolDir)
}

// When a valid token header is present the middleware must not read the
// body at all: no scan, no spool. The application's MultipartReader still
// sees the complete upload.
func TestStreamingMultipartHeaderDoesNotReadBody(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	var bytesReadAtHandlerStart int64
	var parsed mpParsedUpload
	var spy *mpCountingReader

	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		bytesReadAtHandlerStart = spy.bytes
		parsed = mpStreamLikeApp(t, r, appDir)
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)
	// The form also carries a token, but it is deliberately wrong: the
	// header must win and the body must never be scanned.
	upload := mpBuildTokenAfterFile(t, "definitely-wrong-form-token", 32*1024)

	spy = &mpCountingReader{r: bytes.NewReader(upload.body)}
	req := mpNewPOSTRequest(spy, upload.contentType, cookie, masked)
	req.ContentLength = int64(len(upload.body))

	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200, got %d; reason: %v", rec.Code, capture.reason)
	}
	if bytesReadAtHandlerStart != 0 {
		t.Errorf("middleware read the body %d bytes despite a valid token header", bytesReadAtHandlerStart)
	}
	if spy.bytes != int64(len(upload.body)) {
		t.Errorf("application did not consume the full body: spy saw %d bytes, body is %d",
			spy.bytes, len(upload.body))
	}
	if parsed.FileSHA256 != mpSHA256(upload.fileContent) {
		t.Error("file streamed via MultipartReader after header bypass has mismatched content")
	}
	if parsed.TokenValue != "definitely-wrong-form-token" {
		t.Errorf("application should still see the untouched form field, got %q", parsed.TokenValue)
	}
	mpAssertDirEmpty(t, spoolDir)
}

// Short reads from the underlying transport must not break the scan or the
// application's streaming parse. A one-byte-at-a-time reader is used for
// the whole request stream.
func TestStreamingMultipartShortReads(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	var parsed mpParsedUpload
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		parsed = mpStreamLikeApp(t, r, appDir)
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 4096)

	short := &mpShortReadReader{r: bytes.NewReader(upload.body), maxN: 1}
	req := mpNewPOSTRequest(short, upload.contentType, cookie, "")
	req.ContentLength = int64(len(upload.body))

	rec := mpServe(t, h, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("expected 200 under short reads, got %d; reason: %v", rec.Code, capture.reason)
	}
	if capture.reason != nil && atomic.LoadInt32(&capture.failureCalls) != 0 {
		t.Fatalf("unexpected failure: %v", capture.reason)
	}
	if parsed.FileSize != int64(len(upload.fileContent)) ||
		parsed.FileSHA256 != mpSHA256(upload.fileContent) {
		t.Errorf("short-read upload integrity mismatch: size=%d hash=%s", parsed.FileSize, parsed.FileSHA256)
	}
	if parsed.TokenValue != masked {
		t.Errorf("token after file not found under short reads: got %q", parsed.TokenValue)
	}
	if len(parsed.Order) != 2 || parsed.Order[0] != "attachment" || parsed.Order[1] != FormFieldName {
		t.Errorf("unexpected part order: %v", parsed.Order)
	}
	mpAssertDirEmpty(t, spoolDir)
}

// An io.Pipe-backed body (writes block until read, like a real streaming
// request body) must work end-to-end: the scanner drains the prefix through
// the tee, the replay then continues from the pipe tail while the producer
// goroutine finishes writing.
func TestStreamingMultipartPipeBody(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	var parsed mpParsedUpload
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		parsed = mpStreamLikeApp(t, r, appDir)
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 32*1024)

	pr, pw := io.Pipe()
	go func() {
		defer pw.Close()
		if _, err := pw.Write(upload.body); err != nil {
			_ = pw.CloseWithError(err)
		}
	}()

	req := mpNewPOSTRequest(pr, upload.contentType, cookie, "")
	req.ContentLength = int64(len(upload.body))
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("pipe upload should succeed, got %d; reason: %v", rec.Code, capture.reason)
	}
	if parsed.FileSHA256 != mpSHA256(upload.fileContent) {
		t.Error("pipe upload file content mismatch")
	}
	if parsed.TokenValue != masked {
		t.Errorf("token after file not found over pipe: got %q", parsed.TokenValue)
	}
	mpAssertDirEmpty(t, spoolDir)
}

// Budget boundary: the exact number of bytes the scanner consumes to reach
// the token succeeds; one byte less returns ErrMultipartScanBudget, never
// calls the business handler, and leaves no temp files behind.
func TestStreamingMultipartBudgetBoundary(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")

	successCalls := int32(0)
	capture := &mpFailureCapture{}
	h := New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodGet {
			fmt.Fprint(w, Token(r))
			return
		}
		atomic.AddInt32(&successCalls, 1)
		w.WriteHeader(http.StatusOK)
	}))
	h.SetFailureHandler(capture.failureHandler(spoolDir))
	h.EnableStreamingMultipartToken(MultipartTokenLimits{
		TempDir:            spoolDir,
		MaxMemoryBytes:     64,
		MaxTempFileBytes:   1 << 20,
		MaxScanBytes:       1 << 20,
		MaxTokenValueBytes: 4 << 10,
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 512)

	// Probe the exact consumed count with a one-byte reader and a generous
	// budget, using the internal scanner directly.
	probeReq := mpNewPOSTRequest(
		&mpShortReadReader{r: bytes.NewReader(upload.body), maxN: 1},
		upload.contentType, cookie, "")
	probeReq.ContentLength = int64(len(upload.body))

	probeToken, scan, err := scanMultipartToken(probeReq, *h.multipartLimits)
	if err != nil {
		t.Fatalf("probe scan failed: %v", err)
	}
	if len(probeToken) != 2*tokenLength {
		t.Fatalf("probe token length: got %d, want %d (masked)", len(probeToken), 2*tokenLength)
	}
	consumed := scan.tee.consumed
	if consumed <= 0 || consumed > int64(len(upload.body)) {
		t.Fatalf("implausible consumed count %d (body %d)", consumed, len(upload.body))
	}
	if err := scan.close(); err != nil {
		t.Fatalf("probe close: %v", err)
	}
	mpAssertDirEmpty(t, spoolDir)

	// Exactly the measured budget: must succeed.
	h.multipartLimits.MaxScanBytes = consumed
	reqOK := mpNewPOSTRequest(
		&mpShortReadReader{r: bytes.NewReader(upload.body), maxN: 1},
		upload.contentType, cookie, "")
	reqOK.ContentLength = int64(len(upload.body))
	recOK := mpServe(t, h, reqOK)
	if recOK.Code != http.StatusOK {
		t.Fatalf("budget exactly at consumed=%d should succeed, got %d; reason: %v",
			consumed, recOK.Code, capture.reason)
	}
	if got := atomic.LoadInt32(&successCalls); got != 1 {
		t.Errorf("expected success handler once at exact budget, got %d", got)
	}
	mpAssertDirEmpty(t, spoolDir)

	// One byte less: hard budget failure.
	beforeFailures := atomic.LoadInt32(&capture.failureCalls)
	beforeSuccess := atomic.LoadInt32(&successCalls)
	h.multipartLimits.MaxScanBytes = consumed - 1
	reqBad := mpNewPOSTRequest(
		&mpShortReadReader{r: bytes.NewReader(upload.body), maxN: 1},
		upload.contentType, cookie, "")
	reqBad.ContentLength = int64(len(upload.body))
	recBad := mpServe(t, h, reqBad)

	if recBad.Code != FailureCode {
		t.Errorf("budget overrun should yield %d, got %d", FailureCode, recBad.Code)
	}
	if !errors.Is(capture.reason, ErrMultipartScanBudget) {
		t.Errorf("failure reason should wrap ErrMultipartScanBudget, got %v", capture.reason)
	}
	if got := atomic.LoadInt32(&capture.failureCalls) - beforeFailures; got != 1 {
		t.Errorf("expected exactly one failure-handler call, delta=%d", got)
	}
	if got := atomic.LoadInt32(&successCalls) - beforeSuccess; got != 0 {
		t.Errorf("business handler must not run on budget overrun, success delta=%d", got)
	}
	if len(capture.failureDirEntries) == 0 {
		t.Error("expected a spill file to exist while the failure handler ran")
	}
	mpAssertDirEmpty(t, spoolDir)
}

// A temp-file cap that is smaller than the spill tier usage must produce a
// clear ErrMultipartSpoolLimit and clean up.
func TestStreamingMultipartTempFileLimit(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")

	h, capture := mpNewTestHandler(t, MultipartTokenLimits{
		TempDir:            spoolDir,
		MaxMemoryBytes:     8,
		MaxTempFileBytes:   32,
		MaxScanBytes:       1 << 20,
		MaxTokenValueBytes: 4 << 10,
	}, func(w http.ResponseWriter, r *http.Request) {
		t.Error("success handler must not run when the spool limit is exceeded")
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 8*1024)

	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != FailureCode {
		t.Errorf("expected %d, got %d", FailureCode, rec.Code)
	}
	if !errors.Is(capture.reason, ErrMultipartSpoolLimit) {
		t.Errorf("expected ErrMultipartSpoolLimit, got %v", capture.reason)
	}
	if atomic.LoadInt32(&capture.successCalls) != 0 {
		t.Error("business handler was invoked after spool limit")
	}
	mpAssertDirEmpty(t, spoolDir)
}

// A zero-value config must pick the documented defaults, including spilling
// to os.TempDir(), and remove the spill file afterwards.
func TestStreamingMultipartDefaultConfigUsesOSTempDir(t *testing.T) {
	h, capture := mpNewTestHandler(t, MultipartTokenLimits{}, func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)
	// Larger than the default 1 MiB in-memory tier so the spill file is
	// actually created.
	upload := mpBuildTokenAfterFile(t, masked, int(DefaultMultipartTokenMaxMemory)+4096)

	// White-box probe: inspect the spill file location and lifecycle.
	probeReq := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	_, scan, err := scanMultipartToken(probeReq, *h.multipartLimits)
	if err != nil {
		t.Fatalf("probe scan with default config: %v", err)
	}
	if scan.spool.file == nil {
		t.Fatal("expected a temp spill file for a prefix larger than MaxMemoryBytes")
	}
	spillPath := scan.spool.file.Name()
	if filepath.Dir(spillPath) != os.TempDir() {
		t.Errorf("spill file %q is not in os.TempDir() %q", spillPath, os.TempDir())
	}
	if !strings.HasPrefix(filepath.Base(spillPath), "nosurf-multipart-token-") {
		t.Errorf("unexpected spill file name: %q", filepath.Base(spillPath))
	}
	if err := scan.close(); err != nil {
		t.Fatalf("scan close: %v", err)
	}
	if _, err := os.Stat(spillPath); !os.IsNotExist(err) {
		t.Errorf("spill file %s was not removed (stat err=%v)", spillPath, err)
	}

	// End-to-end through the handler with the default config as well.
	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)
	if rec.Code != http.StatusOK {
		t.Fatalf("default-config POST should succeed, got %d; reason: %v", rec.Code, capture.reason)
	}
}

// Invalid boundaries (empty boundary parameter and a boundary that does not
// match the body) must fail clearly and remove any spill file.
func TestStreamingMultipartInvalidBoundaryCleanup(t *testing.T) {
	t.Run("empty boundary parameter", func(t *testing.T) {
		spoolDir := mpMkdir(t, "spool")
		h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
			t.Error("success handler must not run for an invalid boundary")
		})
		cookie, _ := mpIssueToken(t, h)

		req := mpNewPOSTRequest(bytes.NewReader([]byte("whatever")),
			"multipart/form-data; boundary=", cookie, "")
		rec := mpServe(t, h, req)

		if rec.Code != FailureCode {
			t.Errorf("expected %d, got %d", FailureCode, rec.Code)
		}
		if !errors.Is(capture.reason, ErrMultipartBoundary) {
			t.Errorf("expected ErrMultipartBoundary, got %v", capture.reason)
		}
		if atomic.LoadInt32(&capture.successCalls) != 0 {
			t.Error("business handler invoked")
		}
		mpAssertDirEmpty(t, spoolDir)
	})

	t.Run("boundary mismatch with spill", func(t *testing.T) {
		spoolDir := mpMkdir(t, "spool")
		h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
			t.Error("success handler must not run for a mismatched boundary")
		})
		cookie, masked := mpIssueToken(t, h)
		upload := mpBuildTokenAfterFile(t, masked, 128*1024)

		// Body is encoded with upload.boundary, but the header advertises a
		// different one.
		req := mpNewPOSTRequest(bytes.NewReader(upload.body),
			"multipart/form-data; boundary=the-wrong-boundary", cookie, "")
		rec := mpServe(t, h, req)

		if rec.Code != FailureCode {
			t.Errorf("expected %d, got %d; body=%s", FailureCode, rec.Code, rec.Body.String())
		}
		if capture.reason == nil {
			t.Fatal("expected a failure reason")
		}
		if !errors.Is(capture.reason, ErrMultipartMalformed) && !errors.Is(capture.reason, ErrMultipartBoundary) {
			t.Errorf("expected a multipart parse/boundary error, got %v", capture.reason)
		}
		if atomic.LoadInt32(&capture.successCalls) != 0 {
			t.Error("business handler invoked")
		}
		if len(capture.failureDirEntries) == 0 {
			t.Error("expected a spill file to be present during failure handling")
		}
		mpAssertDirEmpty(t, spoolDir)
	})
}

// A structurally valid multipart request with a wrong token fails signature
// verification; the scan spool must still be cleaned up.
func TestStreamingMultipartBadTokenCleansSpool(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		t.Error("success handler must not run for a bad token")
	})

	cookie, _ := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, "this-is-not-a-valid-csrf-token-value", 32*1024)

	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != FailureCode {
		t.Errorf("expected %d, got %d", FailureCode, rec.Code)
	}
	if !errors.Is(capture.reason, ErrBadToken) {
		t.Errorf("expected ErrBadToken, got %v", capture.reason)
	}
	if atomic.LoadInt32(&capture.successCalls) != 0 {
		t.Error("business handler invoked after bad signature")
	}
	if len(capture.failureDirEntries) == 0 {
		t.Error("expected a spill file during failure handling")
	}
	mpAssertDirEmpty(t, spoolDir)
}

// A canceled/broken request body mid-scan must fail and clean up.
func TestStreamingMultipartCanceledRequestCleansSpool(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		t.Error("success handler must not run after a body read failure")
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 64*1024)

	broken := &mpFailAfterReader{
		data:  upload.body,
		after: 128,
		err:   context.Canceled,
	}
	req := mpNewPOSTRequest(broken, upload.contentType, cookie, "")
	req.ContentLength = int64(len(upload.body))
	rec := mpServe(t, h, req)

	if rec.Code != FailureCode {
		t.Errorf("expected %d, got %d", FailureCode, rec.Code)
	}
	if capture.reason == nil {
		t.Fatal("expected a failure reason")
	}
	if atomic.LoadInt32(&capture.successCalls) != 0 {
		t.Error("business handler invoked after cancellation")
	}
	mpAssertDirEmpty(t, spoolDir)
}

// A panic inside the business handler must not leak the spill temp file:
// the deferred scan cleanup runs during panic unwinding.
func TestStreamingMultipartHandlerPanicCleansSpool(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	appDir := mpMkdir(t, "app")

	spoolEntriesDuringPanic := 0
	h, _ := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		// Consume the upload like the real application would, then panic.
		_ = mpStreamLikeApp(t, r, appDir)
		if entries, err := os.ReadDir(spoolDir); err == nil {
			spoolEntriesDuringPanic = len(entries)
		}
		panic("boom: upload handler panicked")
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 64*1024)
	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")

	func() {
		defer func() {
			rec := recover()
			if rec != "boom: upload handler panicked" {
				t.Fatalf("expected the handler panic to propagate, got %v", rec)
			}
		}()
		mpServe(t, h, req)
	}()

	if spoolEntriesDuringPanic != 1 {
		t.Errorf("expected the spill file to exist during the panicked handler, got %d entries", spoolEntriesDuringPanic)
	}
	mpAssertDirEmpty(t, spoolDir)
}

// The existing urlencoded form path must keep working unchanged in
// streaming mode, including token extraction from PostFormValue.
func TestStreamingModeUrlencodedFormUnchanged(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")

	var name string
	h, capture := mpNewTestHandler(t, mpDefaultLimits(spoolDir), func(w http.ResponseWriter, r *http.Request) {
		name = r.PostFormValue("name")
		if got := r.PostFormValue(FormFieldName); got == "" {
			t.Error("urlencoded csrf_token should be available via PostFormValue")
		}
		w.WriteHeader(http.StatusOK)
	})

	cookie, masked := mpIssueToken(t, h)

	body := formBodyR([][]string{
		{"name", "Jolene"},
		{FormFieldName, masked},
	})
	req := mpNewPOSTRequest(body, "application/x-www-form-urlencoded", cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("urlencoded POST should succeed, got %d; reason: %v", rec.Code, capture.reason)
	}
	if name != "Jolene" {
		t.Errorf("PostFormValue name: got %q", name)
	}
	mpAssertDirEmpty(t, spoolDir)
}

// With streaming mode disabled the historical ParseMultipartForm-based path
// still handles a multipart body whose token follows a file part.
func TestDefaultModeMultipartFileAfterTokenStillParses(t *testing.T) {
	var expectedFile []byte
	h := New(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Method == http.MethodGet {
			fmt.Fprint(w, Token(r))
			return
		}
		// The legacy path has already parsed the whole form.
		file, header, err := r.FormFile("attachment")
		if err != nil {
			t.Errorf("FormFile: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		defer file.Close()
		content, err := io.ReadAll(file)
		if err != nil {
			t.Errorf("reading FormFile: %v", err)
		}
		if !bytes.Equal(content, expectedFile) {
			t.Errorf("legacy multipart file content mismatch: %d bytes", len(content))
		}
		if header.Filename != "report.txt" {
			t.Errorf("legacy multipart file name: %q", header.Filename)
		}
		if r.PostFormValue(FormFieldName) == "" {
			t.Error("token field should be parsed by the legacy path")
		}
		w.WriteHeader(http.StatusOK)
	}))
	capture := &mpFailureCapture{}
	h.SetFailureHandler(capture.failureHandler(""))

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 4096)
	expectedFile = upload.fileContent
	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != http.StatusOK {
		t.Fatalf("default-mode multipart POST should succeed, got %d; reason: %v",
			rec.Code, capture.reason)
	}
}

// An over-large token field value is rejected with a clear sentinel error
// and the scan handle is closed.
func TestStreamingMultipartTokenFieldTooLarge(t *testing.T) {
	spoolDir := mpMkdir(t, "spool")
	limits := MultipartTokenLimits{
		TempDir:            spoolDir,
		MaxMemoryBytes:     1 << 20,
		MaxTempFileBytes:   1 << 20,
		MaxScanBytes:       1 << 20,
		MaxTokenValueBytes: 16,
	}
	h, capture := mpNewTestHandler(t, limits, func(w http.ResponseWriter, r *http.Request) {
		t.Error("success handler must not run for an oversized token field")
	})

	cookie, masked := mpIssueToken(t, h)
	upload := mpBuildTokenAfterFile(t, masked, 16)

	req := mpNewPOSTRequest(bytes.NewReader(upload.body), upload.contentType, cookie, "")
	rec := mpServe(t, h, req)

	if rec.Code != FailureCode {
		t.Errorf("expected %d for oversized token field, got %d", FailureCode, rec.Code)
	}
	if !errors.Is(capture.reason, ErrMultipartTokenTooLarge) {
		t.Errorf("expected ErrMultipartTokenTooLarge, got %v", capture.reason)
	}
	if atomic.LoadInt32(&capture.successCalls) != 0 {
		t.Error("business handler invoked for oversized token")
	}
	mpAssertDirEmpty(t, spoolDir)
}
