// Command rotation-demo drives the real sessions.Enable middleware through a
// complete live key-rotation scenario:
//
//  1. a session cookie is created under the original key K1;
//  2. RotateKeys publishes K2 (with K1 retained as an old key) without
//     stopping the HTTP route;
//  3. two concurrent requests carrying the same K1 cookie read the page:
//     they share one Open and one read-only rekey Seal, receive the same K2
//     cookie value with the original absolute expiry and attributes, and
//     each compute its own remaining MaxAge;
//  4. the browser-style client continues editing with the rekeyed cookie,
//     which is encoded independently by the write path.
//
// The counters in .task-output/rotation.json come from a counting wrapper
// around the real sessions.SecretboxCodec; they are never hard-coded.
package main

import (
	"bytes"
	"encoding/gob"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"sync/atomic"
	"time"

	"github.com/golangcollege/sessions"
)

// countingCodec delegates every operation to the real SecretboxCodec and
// counts the calls that pass through the shared group machinery.
type countingCodec struct {
	inner sessions.SecretboxCodec
	opens int64
	seals int64
}

var _ sessions.TokenCodec = (*countingCodec)(nil)

func (c *countingCodec) Open(token string, keys [][32]byte) ([]byte, int, error) {
	atomic.AddInt64(&c.opens, 1)
	return c.inner.Open(token, keys)
}

func (c *countingCodec) Seal(plain []byte, key [32]byte) (string, error) {
	atomic.AddInt64(&c.seals, 1)
	return c.inner.Seal(plain, key)
}

type demoBlob struct {
	Data   map[string]interface{}
	Expiry time.Time
}

func decodeWithKey(token string, key []byte) (*demoBlob, error) {
	var k [32]byte
	copy(k[:], key)
	plain, _, err := sessions.SecretboxCodec{}.Open(token, [][32]byte{k})
	if err != nil {
		return nil, err
	}
	var b demoBlob
	if err := gob.NewDecoder(bytes.NewReader(plain)).Decode(&b); err != nil {
		return nil, err
	}
	return &b, nil
}

type demoResult struct {
	code    int
	body    string
	cookies []*http.Cookie
}

func serveThrough(h http.Handler, cookie, target string) demoResult {
	rr := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, target, nil)
	if cookie != "" {
		req.Header.Set("Cookie", "session="+cookie)
	}
	h.ServeHTTP(rr, req)
	return demoResult{code: rr.Code, body: rr.Body.String(), cookies: rr.Result().Cookies()}
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "rotation-demo failed:", err)
		os.Exit(1)
	}
}

func run() error {
	k1 := bytes.Repeat([]byte{1}, 32)
	k2 := bytes.Repeat([]byte{2}, 32)

	codec := &countingCodec{}
	s := sessions.New(k1)
	s.Codec = codec
	s.Lifetime = 30 * time.Minute

	// Channel rendezvous making the two concurrent reads a fixed interleaving:
	// both handlers park after joining the shared group, then are released
	// together so the coalesced Open/Seal path is exercised deterministically.
	readEntered := make(chan struct{}, 2)
	releaseRead := make(chan struct{})
	barrierActive := int32(1)

	mux := http.NewServeMux()
	mux.HandleFunc("/create", func(w http.ResponseWriter, r *http.Request) {
		s.Put(r, "name", "Ada")
		s.Put(r, "data", []byte{1, 2, 3})
		w.WriteHeader(http.StatusCreated)
		fmt.Fprint(w, "created")
	})
	mux.HandleFunc("/read", func(w http.ResponseWriter, r *http.Request) {
		if atomic.LoadInt32(&barrierActive) == 1 {
			readEntered <- struct{}{}
			<-releaseRead
		}
		fmt.Fprint(w, s.GetString(r, "name"))
	})
	mux.HandleFunc("/edit", func(w http.ResponseWriter, r *http.Request) {
		s.Put(r, "name", "Grace")
		s.Put(r, "note", []byte("continued"))
		fmt.Fprint(w, "edited")
	})
	h := s.Enable(mux)

	// Step 1: issue the original K1 cookie through the real route.
	created := serveThrough(h, "", "/create")
	if created.code != http.StatusCreated || created.body != "created" || len(created.cookies) != 1 {
		return fmt.Errorf("create request unexpected: code=%d body=%q cookies=%d", created.code, created.body, len(created.cookies))
	}
	oldCookie := created.cookies[0].Value
	oldBlob, err := decodeWithKey(oldCookie, k1)
	if err != nil {
		return fmt.Errorf("decode original cookie: %w", err)
	}

	// Step 2: online key publication while the route keeps serving.
	if err := s.RotateKeys(k2, k1); err != nil {
		return fmt.Errorf("rotate keys: %w", err)
	}
	atomic.StoreInt64(&codec.opens, 0)
	atomic.StoreInt64(&codec.seals, 0)

	// Step 3: two parallel page requests with the identical old cookie.
	type readOutcome struct{ res demoResult }
	outCh := make(chan readOutcome, 2)
	started := time.Now()
	for i := 0; i < 2; i++ {
		go func() { outCh <- readOutcome{res: serveThrough(h, oldCookie, "/read")} }()
	}
	for i := 0; i < 2; i++ {
		select {
		case <-readEntered:
		case <-time.After(10 * time.Second):
			return fmt.Errorf("timed out waiting for concurrent read %d to enter handler", i)
		}
	}
	close(releaseRead)

	readResponses := 0
	var rekeyCookie string
	var reads []demoResult
	for i := 0; i < 2; i++ {
		var out readOutcome
		select {
		case out = <-outCh:
		case <-time.After(10 * time.Second):
			return fmt.Errorf("timed out collecting concurrent read %d", i)
		}
		res := out.res
		if res.code != http.StatusOK || res.body != "Ada" {
			return fmt.Errorf("concurrent read %d unexpected: code=%d body=%q", i, res.code, res.body)
		}
		if len(res.cookies) != 1 || res.cookies[0].Name != "session" || res.cookies[0].Value == "" {
			return fmt.Errorf("concurrent read %d missing rekey cookie: %+v", i, res.cookies)
		}
		if rekeyCookie == "" {
			rekeyCookie = res.cookies[0].Value
		} else if res.cookies[0].Value != rekeyCookie {
			return fmt.Errorf("group members produced different shared cookie values")
		}
		reads = append(reads, res)
		readResponses++
	}
	atomic.StoreInt32(&barrierActive, 0)

	sharedOpenCalls := int(atomic.LoadInt64(&codec.opens))
	sharedSealCalls := int(atomic.LoadInt64(&codec.seals))

	rekeyBlob, err := decodeWithKey(rekeyCookie, k2)
	if err != nil {
		return fmt.Errorf("decode shared rekey cookie under K2: %w", err)
	}
	if rekeyBlob.Data["name"] != "Ada" {
		return fmt.Errorf("rekey preserved wrong data: %v", rekeyBlob.Data["name"])
	}
	if !rekeyBlob.Expiry.Equal(oldBlob.Expiry) {
		return fmt.Errorf("rekey changed absolute expiry: old=%v new=%v", oldBlob.Expiry, rekeyBlob.Expiry)
	}
	for i, res := range reads {
		maxAge := res.cookies[0].MaxAge
		if maxAge < 1790 || maxAge > 1801 {
			return fmt.Errorf("read %d computed unexpected remaining MaxAge=%d", i, maxAge)
		}
	}

	// Step 4: continue editing with the rekeyed cookie; the write path
	// encodes this request's own cache independently.
	sealsBeforeEdit := atomic.LoadInt64(&codec.seals)
	edited := serveThrough(h, rekeyCookie, "/edit")
	if edited.code != http.StatusOK || edited.body != "edited" || len(edited.cookies) != 1 {
		return fmt.Errorf("edit request unexpected: code=%d body=%q cookies=%d", edited.code, edited.body, len(edited.cookies))
	}
	editCookie := edited.cookies[0].Value
	isolatedSealCalls := atomic.LoadInt64(&codec.seals) - sealsBeforeEdit
	editBlob, err := decodeWithKey(editCookie, k2)
	if err != nil {
		return fmt.Errorf("decode edited cookie under K2: %w", err)
	}
	if editBlob.Data["name"] != "Grace" {
		return fmt.Errorf("edit did not persist name: %v", editBlob.Data["name"])
	}
	if !editBlob.Expiry.Equal(oldBlob.Expiry) {
		return fmt.Errorf("edit changed absolute expiry")
	}

	follow := serveThrough(h, editCookie, "/read")
	if follow.code != http.StatusOK || follow.body != "Grace" {
		return fmt.Errorf("follow-up read after edit unexpected: code=%d body=%q", follow.code, follow.body)
	}

	isolatedWrites := isolatedSealCalls == 1 &&
		editBlob.Data["name"] == "Grace" &&
		follow.body == "Grace"

	report := map[string]interface{}{
		"readResponses":   readResponses,
		"sharedOpenCalls": sharedOpenCalls,
		"sharedSealCalls": sharedSealCalls,
		"isolatedWrites":  isolatedWrites,
	}
	if err := os.MkdirAll(".task-output", 0o755); err != nil {
		return fmt.Errorf("create output dir: %w", err)
	}
	outPath := filepath.Join(".task-output", "rotation.json")
	data, err := json.MarshalIndent(report, "", "  ")
	if err != nil {
		return fmt.Errorf("marshal report: %w", err)
	}
	if err := os.WriteFile(outPath, data, 0o644); err != nil {
		return fmt.Errorf("write report: %w", err)
	}

	fmt.Printf("ROTATION_DEMO_OK elapsed=%s report=%s\n", time.Since(started).Round(time.Millisecond), outPath)
	return nil
}
