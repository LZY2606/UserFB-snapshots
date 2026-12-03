// Package tasksupport contains the task-driven regression suite for live
// key publication and shared read-only rotation groups. Every interleaving is
// fixed with channels and all cryptographic calls delegate to the real
// sessions.SecretboxCodec through a counting/blocking wrapper.
package tasksupport

import (
	"bytes"
	"encoding/base64"
	"encoding/gob"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/golangcollege/sessions"
	"github.com/golangcollege/sessions/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Test infrastructure
// ---------------------------------------------------------------------------

var errCodecBoom = errors.New("tasksupport: scripted codec failure")

func repKey(b byte) []byte { return bytes.Repeat([]byte{b}, 32) }

func keyArrays(keys ...[]byte) [][32]byte {
	out := make([][32]byte, 0, len(keys))
	for _, k := range keys {
		var a [32]byte
		copy(a[:], k)
		out = append(out, a)
	}
	return out
}

// testCodec wraps the real SecretboxCodec so tests can count calls and fix
// interleavings. It never substitutes a fake authentication/encryption
// result: every successful call is delegated to the real codec.
type testCodec struct {
	inner sessions.SecretboxCodec

	opens int64
	seals int64

	// Block Open when the presented token equals blockOpenToken.
	blockOpenToken string
	openEntered    chan struct{}
	openRelease    chan struct{}

	// Block the blockSealN-th Seal call (1-based within the current count).
	blockSealN  int64
	sealEntered chan struct{}
	sealRelease chan struct{}

	failOpen int32
	failSeal int32
}

var _ sessions.TokenCodec = (*testCodec)(nil)

func newTestCodec() *testCodec { return &testCodec{inner: sessions.SecretboxCodec{}} }

func (w *testCodec) Open(token string, keys [][32]byte) ([]byte, int, error) {
	atomic.AddInt64(&w.opens, 1)
	if atomic.LoadInt32(&w.failOpen) == 1 {
		return nil, -1, errCodecBoom
	}
	if w.blockOpenToken != "" && token == w.blockOpenToken {
		if w.openEntered != nil {
			select {
			case w.openEntered <- struct{}{}:
			default:
			}
		}
		if w.openRelease != nil {
			<-w.openRelease
		}
	}
	return w.inner.Open(token, keys)
}

func (w *testCodec) Seal(plain []byte, key [32]byte) (string, error) {
	n := atomic.AddInt64(&w.seals, 1)
	if atomic.LoadInt32(&w.failSeal) == 1 {
		return "", errCodecBoom
	}
	if w.blockSealN != 0 && n == w.blockSealN {
		if w.sealEntered != nil {
			select {
			case w.sealEntered <- struct{}{}:
			default:
			}
		}
		if w.sealRelease != nil {
			<-w.sealRelease
		}
	}
	return w.inner.Seal(plain, key)
}

func (w *testCodec) openCount() int { return int(atomic.LoadInt64(&w.opens)) }
func (w *testCodec) sealCount() int { return int(atomic.LoadInt64(&w.seals)) }
func (w *testCodec) resetCounts() {
	atomic.StoreInt64(&w.opens, 0)
	atomic.StoreInt64(&w.seals, 0)
}

// barrier parks every handler member after it has joined its group and run
// its handler up to the barrier; the test releases all members at once.
type barrier struct {
	entered chan struct{}
	release chan struct{}
}

func newBarrier(members int) *barrier {
	return &barrier{
		entered: make(chan struct{}, members),
		release: make(chan struct{}),
	}
}

func (b *barrier) wait() {
	b.entered <- struct{}{}
	<-b.release
}

func (b *barrier) open() { close(b.release) }

func waitSig(c *taskcheck.C, ch <-chan struct{}, what string) bool {
	select {
	case <-ch:
		return true
	case <-time.After(20 * time.Second):
		c.Check(false, "timed out waiting for %s", what)
		return false
	}
}

type httpResult struct {
	code      int
	body      string
	cookies   []*http.Cookie
	setCookie []string
}

func servePath(h http.Handler, cookie, path string) httpResult {
	rr := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, path, nil)
	if cookie != "" {
		req.Header.Set("Cookie", "session="+cookie)
	}
	h.ServeHTTP(rr, req)
	return httpResult{
		code:      rr.Code,
		body:      rr.Body.String(),
		cookies:   rr.Result().Cookies(),
		setCookie: rr.Header().Values("Set-Cookie"),
	}
}

func serve(h http.Handler, cookie string) httpResult { return servePath(h, cookie, "/") }

func serveAsyncPath(h http.Handler, cookie, path string) <-chan httpResult {
	ch := make(chan httpResult, 1)
	go func() { ch <- servePath(h, cookie, path) }()
	return ch
}

func serveAsync(h http.Handler, cookie string) <-chan httpResult {
	return serveAsyncPath(h, cookie, "/")
}

func waitResult(c *taskcheck.C, ch <-chan httpResult, what string) httpResult {
	select {
	case r := <-ch:
		return r
	case <-time.After(20 * time.Second):
		c.Check(false, "timed out waiting for %s response", what)
		return httpResult{}
	}
}

func sessionCookieValue(r httpResult) string {
	for _, ck := range r.cookies {
		if ck.Name == "session" {
			return ck.Value
		}
	}
	return ""
}

// testBlob mirrors the exported fields of sessions.cache so the external
// test package can inspect decoded session contents.
type testBlob struct {
	Data   map[string]interface{}
	Expiry time.Time
}

func decodeBlob(token string, keys ...[]byte) (*testBlob, error) {
	plain, _, err := sessions.SecretboxCodec{}.Open(token, keyArrays(keys...))
	if err != nil {
		return nil, err
	}
	var b testBlob
	if err := gob.NewDecoder(bytes.NewReader(plain)).Decode(&b); err != nil {
		return nil, err
	}
	return &b, nil
}

func nameHandler(s *sessions.Session) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, s.GetString(r, "name"))
	})
}

// createCookie drives a real write request through Enable and returns the
// issued session cookie value.
func createCookie(c *taskcheck.C, s *sessions.Session, name string, data []byte) string {
	h := s.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		s.Put(r, "name", name)
		if data != nil {
			s.Put(r, "data", data)
		}
		w.WriteHeader(http.StatusCreated)
		fmt.Fprint(w, "created")
	}))
	r := serve(h, "")
	c.Check(r.code == http.StatusCreated, "create request status=%d body=%q", r.code, r.body)
	c.Check(r.body == "created", "create request body=%q", r.body)
	c.Check(len(r.cookies) == 1, "create issued exactly one cookie, got %d", len(r.cookies))
	if len(r.cookies) != 1 {
		return ""
	}
	return r.cookies[0].Value
}

// ---------------------------------------------------------------------------
// TestKeyPublication: RotateKeys validation, atomic publication, copies,
// generations, static old-key fallback and key withdrawal.
// ---------------------------------------------------------------------------

func TestKeyPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		k1 := repKey(1)

		// Invalid key lengths are rejected and do not change published state.
		s := sessions.New(k1)
		wc := newTestCodec()
		s.Codec = wc
		oldCookie := createCookie(c, s, "Ada", []byte{1, 2, 3})

		c.Check(s.RotateKeys([]byte("too-short")) != nil, "short primary must fail")
		c.Check(s.RotateKeys(repKey(2), []byte("short-old")) != nil, "short old key must fail")
		c.Check(s.RotateKeys(repKey(2), repKey(3), []byte("x")) != nil, "one bad old key fails the whole call")

		r := serve(s.Enable(nameHandler(s)), oldCookie)
		c.Check(r.code == 200 && r.body == "Ada", "published state unchanged after failed rotations: code=%d body=%q", r.code, r.body)

		// Publication copies every input slice; mutating the caller's slices
		// afterwards cannot affect the service key.
		s2 := sessions.New(k1)
		primary := repKey(7)
		old := repKey(9)
		c.Check(s2.RotateKeys(primary, old) == nil, "valid rotation accepted")
		for i := range primary {
			primary[i] = 0xFF
		}
		for i := range old {
			old[i] = 0xFF
		}
		copiedCookie := createCookie(c, s2, "Copy", nil)
		b7, err := decodeBlob(copiedCookie, repKey(7))
		c.Check(err == nil && b7 != nil && b7.Data["name"] == "Copy", "cookie sealed with copied published primary")
		_, errMutated := decodeBlob(copiedCookie, repKey(0xFF))
		c.Check(errMutated != nil, "mutated caller bytes are not the published key")

		// A successful call forms a new generation; retained old keys keep
		// existing cookies readable and the read-only old cookie is reissued.
		s3 := sessions.New(k1)
		c3 := createCookie(c, s3, "Ada", nil)
		c.Check(s3.RotateKeys(repKey(2), k1) == nil, "publish generation K2 with K1 fallback")
		rr := serve(s3.Enable(nameHandler(s3)), c3)
		c.Check(rr.code == 200 && rr.body == "Ada", "old cookie accepted through retained old key")
		c.Check(len(rr.cookies) == 1 && rr.cookies[0].Value != c3, "old-key read is reissued with a new cookie")
		b2, err := decodeBlob(rr.cookies[0].Value, repKey(2))
		c.Check(err == nil && b2 != nil && b2.Data["name"] == "Ada", "reissued cookie authenticated by new primary")

		// Withdrawal: rotating with no old keys makes the previous cookie
		// resolve to an empty session; the business handler still runs and
		// no application error or premature success is produced.
		s4 := sessions.New(k1)
		c4 := createCookie(c, s4, "Ada", nil)
		c.Check(s4.RotateKeys(repKey(2)) == nil, "publish K2 without old keys (withdrawal)")
		withdrawHandler := s4.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprintf(w, "handler:name=%q", s4.GetString(r, "name"))
		}))
		r4 := serve(withdrawHandler, c4)
		c.Check(r4.code == 200, "withdrawn cookie request stays 200, got %d", r4.code)
		c.Check(r4.body == `handler:name=""`, "withdrawn cookie yields empty session, got %q", r4.body)
		c.Check(len(r4.cookies) == 0, "empty session issues no Set-Cookie")

		// Unknown / malformed / corrupted cookies follow the same rule.
		for _, bad := range []string{"!!!!", "@@@@", strings.Repeat("A", 64)} {
			rb := serve(withdrawHandler, bad)
			c.Check(rb.code == 200 && rb.body == `handler:name=""`, "malformed cookie %q -> empty session (code=%d body=%q)", bad, rb.code, rb.body)
			c.Check(len(rb.cookies) == 0, "malformed cookie %q issues no cookie", bad)
		}
		junk := make([]byte, 48) // valid base64 length, but no valid secretbox
		junkToken := base64.RawURLEncoding.EncodeToString(junk)
		rj := serve(withdrawHandler, junkToken)
		c.Check(rj.code == 200 && rj.body == `handler:name=""`, "corrupt authenticated token -> empty session")
	})
}

// ---------------------------------------------------------------------------
// TestRequestGroups: sharing scope, late join, release/re-auth and the three
// isolation axes (cookie string, Session instance, read generation).
// ---------------------------------------------------------------------------

func TestRequestGroups(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		k1 := repKey(1)

		// Same Session + identical cookie + same read generation share one
		// Open. The second request enters only after the leader has finished
		// authentication and is parked in its handler.
		s := sessions.New(k1)
		wc := newTestCodec()
		s.Codec = wc
		cookie := createCookie(c, s, "Ada", []byte{1, 2, 3})
		wc.resetCounts()

		bar := newBarrier(2)
		h := s.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			bar.wait()
			fmt.Fprint(w, s.GetString(r, "name"))
		}))

		r1 := serveAsync(h, cookie)
		c.Check(waitSig(c, bar.entered, "leader parked in handler after auth"), "leader reached handler")
		r2 := serveAsync(h, cookie)
		c.Check(waitSig(c, bar.entered, "late member joined group"), "late member reached handler")
		bar.open()
		res1 := waitResult(c, r1, "group leader")
		res2 := waitResult(c, r2, "late group member")

		c.Check(res1.code == 200 && res1.body == "Ada", "leader body=%q code=%d", res1.body, res1.code)
		c.Check(res2.code == 200 && res2.body == "Ada", "late member body=%q code=%d", res2.body, res2.code)
		c.Check(wc.openCount() == 1, "exactly one shared Open, got %d", wc.openCount())
		c.Check(wc.sealCount() == 0, "primary-key reads perform no Seal, got %d", wc.sealCount())
		c.Check(len(res1.cookies) == 0 && len(res2.cookies) == 0, "primary-hit group sends no Set-Cookie")

		// After the last member completes Enable the record is released;
		// the same cookie must authenticate again.
		res3 := serve(h, cookie)
		c.Check(res3.code == 200 && res3.body == "Ada", "post-release re-read body=%q", res3.body)
		c.Check(wc.openCount() == 2, "released group re-authenticates, opens=%d", wc.openCount())

		// Different Session instances never merge, even with the same cookie.
		sa := sessions.New(k1)
		wa := newTestCodec()
		sa.Codec = wa
		ca := createCookie(c, sa, "Ada", nil)
		sb := sessions.New(k1)
		wb := newTestCodec()
		sb.Codec = wb
		cb := createCookie(c, sb, "Bob", nil)
		wa.resetCounts()
		wb.resetCounts()
		ra := serveAsync(sa.Enable(nameHandler(sa)), ca)
		rb := serveAsync(sb.Enable(nameHandler(sb)), cb)
		ara := waitResult(c, ra, "session A")
		brb := waitResult(c, rb, "session B")
		c.Check(ara.body == "Ada" && brb.body == "Bob", "separate Sessions read their data")
		c.Check(wa.openCount() == 1 && wb.openCount() == 1, "different Sessions have separate groups (A=%d B=%d)", wa.openCount(), wb.openCount())

		// Different cookie strings on the same Session never merge.
		sc := sessions.New(k1)
		wc2 := newTestCodec()
		sc.Codec = wc2
		cc1 := createCookie(c, sc, "One", nil)
		cc2 := createCookie(c, sc, "Two", nil)
		wc2.resetCounts()
		hc := sc.Enable(nameHandler(sc))
		x1 := serveAsync(hc, cc1)
		x2 := serveAsync(hc, cc2)
		o1 := waitResult(c, x1, "cookie one")
		o2 := waitResult(c, x2, "cookie two")
		c.Check(o1.body == "One" && o2.body == "Two", "distinct cookies return distinct data")
		c.Check(wc2.openCount() == 2, "distinct cookie strings -> two Opens, got %d", wc2.openCount())

		// Different read generations never merge: the gen-0 request is
		// parked in its handler while RotateKeys publishes gen-1; the new
		// request authenticates with the new snapshot on its own group.
		sd := sessions.New(k1)
		wd := newTestCodec()
		sd.Codec = wd
		cd := createCookie(c, sd, "Ada", nil)
		wd.resetCounts()
		barD := newBarrier(2)
		hd := sd.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			barD.wait()
			fmt.Fprint(w, sd.GetString(r, "name"))
		}))
		d1 := serveAsync(hd, cd)
		c.Check(waitSig(c, barD.entered, "generation 0 member parked"), "gen0 member in handler")
		c.Check(sd.RotateKeys(repKey(2), k1) == nil, "rotation between generations")
		d2 := serveAsync(hd, cd)
		c.Check(waitSig(c, barD.entered, "generation 1 member parked"), "gen1 member in handler")
		barD.open()
		rd1 := waitResult(c, d1, "generation 0 request")
		rd2 := waitResult(c, d2, "generation 1 request")
		c.Check(rd1.body == "Ada" && rd2.body == "Ada", "both generations read the session data")
		c.Check(wd.openCount() == 2, "generations do not share authentication: opens=%d", wd.openCount())
		c.Check(len(rd1.cookies) == 1 && len(rd2.cookies) == 1, "both generations rekey their responses")
		bD1, e1 := decodeBlob(sessionCookieValue(rd1), repKey(2))
		bD2, e2 := decodeBlob(sessionCookieValue(rd2), repKey(2))
		c.Check(e1 == nil && e2 == nil && bD1.Data["name"] == "Ada" && bD2.Data["name"] == "Ada", "both generation responses valid under K2")
	})
}

// ---------------------------------------------------------------------------
// TestResponseRekey: read-only reissue semantics, shared single seal with
// identical cookie values and preserved expiry/attributes, rotation during
// Open and during Seal, and failure retry.
// ---------------------------------------------------------------------------

func TestResponseRekey(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		k1 := repKey(1)
		k2 := repKey(2)
		k3 := repKey(3)

		// Concurrent group rekey after rotation: one Open and one shared
		// Seal; both responses carry the same token; Data, absolute Expiry
		// and cookie attributes are preserved; MaxAge is the remaining time.
		s := sessions.New(k1)
		wc := newTestCodec()
		s.Codec = wc
		s.Lifetime = 30 * time.Minute
		s.Path = "/app"
		s.Domain = "example.com"
		s.Secure = true
		s.HttpOnly = true
		s.SameSite = http.SameSiteStrictMode
		c1 := createCookie(c, s, "Ada", []byte{1, 2, 3})
		blob1, err := decodeBlob(c1, k1)
		c.Check(err == nil && blob1 != nil, "original cookie decodes under K1")
		c.Check(s.RotateKeys(k2, k1) == nil, "publish K2 with K1 fallback")
		wc.resetCounts()

		bar := newBarrier(2)
		h := s.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			bar.wait()
			fmt.Fprint(w, s.GetString(r, "name"))
		}))
		r1 := serveAsync(h, c1)
		c.Check(waitSig(c, bar.entered, "rekey member 1"), "rekey member1 parked")
		r2 := serveAsync(h, c1)
		c.Check(waitSig(c, bar.entered, "rekey member 2"), "rekey member2 parked")
		bar.open()
		a := waitResult(c, r1, "rekey response 1")
		b := waitResult(c, r2, "rekey response 2")

		c.Check(a.code == 200 && a.body == "Ada" && b.code == 200 && b.body == "Ada", "both rekey reads return Data")
		c.Check(wc.openCount() == 1, "shared rekey Open once: %d", wc.openCount())
		c.Check(wc.sealCount() == 1, "shared rekey Seal once: %d", wc.sealCount())
		c.Check(len(a.setCookie) == 1 && len(b.setCookie) == 1, "each response registers exactly one Set-Cookie")
		va := sessionCookieValue(a)
		vb := sessionCookieValue(b)
		c.Check(va != "" && va == vb, "group members receive identical cookie value")

		wantExpires := time.Unix(blob1.Expiry.Unix()+1, 0).UTC()
		for idx, rr := range []httpResult{a, b} {
			ck := rr.cookies[0]
			c.Check(ck.Name == "session", "response %d cookie name", idx)
			c.Check(ck.Path == "/app", "response %d Path preserved: %q", idx, ck.Path)
			c.Check(ck.Domain == "example.com", "response %d Domain preserved: %q", idx, ck.Domain)
			c.Check(ck.Secure, "response %d Secure preserved", idx)
			c.Check(ck.HttpOnly, "response %d HttpOnly preserved", idx)
			c.Check(ck.SameSite == http.SameSiteStrictMode, "response %d SameSite preserved: %v", idx, ck.SameSite)
			c.Check(ck.MaxAge >= 1790 && ck.MaxAge <= 1801, "response %d MaxAge is remaining lifetime not renewal: %d", idx, ck.MaxAge)
			c.Check(ck.Expires.Equal(wantExpires), "response %d absolute Expiry preserved: got=%v want=%v", idx, ck.Expires, wantExpires)
			bb, derr := decodeBlob(ck.Value, k2)
			c.Check(derr == nil && bb != nil, "response %d rekey cookie opens under K2", idx)
			c.Check(bb.Data["name"] == "Ada", "response %d Data name preserved", idx)
			data, ok := bb.Data["data"].([]byte)
			c.Check(ok && bytes.Equal(data, []byte{1, 2, 3}), "response %d Data bytes preserved", idx)
			c.Check(bb.Expiry.Equal(blob1.Expiry), "response %d gob Expiry exactly preserved", idx)
			_, _, oldErr := sessions.SecretboxCodec{}.Open(ck.Value, keyArrays(k1))
			c.Check(oldErr != nil, "response %d token is sealed with K2 not K1", idx)
		}
		c.Check(strings.Contains(a.setCookie[0], "Path=/app"), "raw header carries Path")
		c.Check(strings.Contains(a.setCookie[0], "Domain=example.com"), "raw header carries Domain")
		c.Check(strings.Contains(a.setCookie[0], "Secure"), "raw header carries Secure")
		c.Check(strings.Contains(a.setCookie[0], "SameSite=Strict"), "raw header carries SameSite")

		// Rotation while Open is blocked: the in-flight request keeps its
		// entry snapshot and authenticates; RotateKeys never waits; the
		// commit rekeys against the new primary.
		sB := sessions.New(k1)
		wB := newTestCodec()
		sB.Codec = wB
		cB := createCookie(c, sB, "Ada", nil)
		wB.resetCounts()
		wB.blockOpenToken = cB
		wB.openEntered = make(chan struct{}, 1)
		wB.openRelease = make(chan struct{})
		chB := serveAsync(sB.Enable(nameHandler(sB)), cB)
		c.Check(waitSig(c, wB.openEntered, "blocked Open entered"), "Open is blocked inside wrapper")
		start := time.Now()
		c.Check(sB.RotateKeys(k2, k1) == nil, "rotate while Open blocked")
		c.Check(time.Since(start) < 2*time.Second, "RotateKeys must not wait on blocked Open")
		close(wB.openRelease)
		rB := waitResult(c, chB, "read with rotation during auth")
		c.Check(rB.code == 200 && rB.body == "Ada", "in-flight request authenticated with old snapshot")
		c.Check(len(rB.cookies) == 1, "read-time primary change still triggers rekey")
		bB, err := decodeBlob(sessionCookieValue(rB), k2)
		c.Check(err == nil && bB != nil && bB.Data["name"] == "Ada", "read-race cookie sealed by K2")
		c.Check(wB.openCount() == 1, "read-race group performed one Open: %d", wB.openCount())

		// Rotation while the shared Seal is blocked: the stale generation's
		// token must not be registered; the group re-merges under the newest
		// generation and both members get the same latest cookie.
		sC := sessions.New(k1)
		wC := newTestCodec()
		sC.Codec = wC
		cC := createCookie(c, sC, "Ada", nil)
		c.Check(sC.RotateKeys(k2, k1) == nil, "publish G1(K2,K1) before the reads")
		wC.resetCounts()
		wC.blockSealN = 1
		wC.sealEntered = make(chan struct{}, 1)
		wC.sealRelease = make(chan struct{})
		barC := newBarrier(2)
		hC := sC.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			barC.wait()
			fmt.Fprint(w, sC.GetString(r, "name"))
		}))
		rc1Ch := serveAsync(hC, cC)
		c.Check(waitSig(c, barC.entered, "seal-race member 1"), "seal-race member1 parked")
		rc2Ch := serveAsync(hC, cC)
		c.Check(waitSig(c, barC.entered, "seal-race member 2"), "seal-race member2 parked")
		barC.open()
		c.Check(waitSig(c, wC.sealEntered, "first shared Seal blocked"), "shared Seal blocked")
		c.Check(sC.RotateKeys(k3, k2, k1) == nil, "publish G2(K3) during blocked Seal")
		close(wC.sealRelease)
		rc1 := waitResult(c, rc1Ch, "seal-race response 1")
		rc2 := waitResult(c, rc2Ch, "seal-race response 2")
		c.Check(rc1.body == "Ada" && rc2.body == "Ada", "seal-race members read Data")
		c.Check(wC.openCount() == 1, "seal-race shared Open once: %d", wC.openCount())
		c.Check(wC.sealCount() == 2, "stale seal discarded and latest-generation reseal: %d", wC.sealCount())
		vc1 := sessionCookieValue(rc1)
		vc2 := sessionCookieValue(rc2)
		c.Check(vc1 != "" && vc1 == vc2, "both members register the re-merged cookie")
		bC1, eC1 := decodeBlob(vc1, k3)
		bC2, eC2 := decodeBlob(vc2, k3)
		c.Check(eC1 == nil && eC2 == nil && bC1.Data["name"] == "Ada" && bC2.Data["name"] == "Ada", "registered cookies sealed by latest K3")
		_, _, eK2 := sessions.SecretboxCodec{}.Open(vc1, keyArrays(k2))
		c.Check(eK2 != nil, "the stale K2 encryption never reached a response header")

		// Authentication codec failure reaches only this request's
		// ErrorHandler, the business handler is skipped, and a retry after
		// recovery re-authenticates (no cached failure).
		sD := sessions.New(k1)
		wD := newTestCodec()
		sD.Codec = wD
		cD := createCookie(c, sD, "Ada", nil)
		wD.resetCounts()
		var mu sync.Mutex
		var reported []error
		sD.ErrorHandler = func(rw http.ResponseWriter, req *http.Request, err error) {
			mu.Lock()
			reported = append(reported, err)
			mu.Unlock()
			rw.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(rw, "AUTH-ERROR")
		}
		handlerRan := int32(0)
		hD := sD.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			atomic.AddInt32(&handlerRan, 1)
			fmt.Fprint(w, "BUSINESS")
		}))
		atomic.StoreInt32(&wD.failOpen, 1)
		rd1 := serve(hD, cD)
		c.Check(rd1.code == 500 && rd1.body == "AUTH-ERROR", "auth error routed to ErrorHandler: code=%d body=%q", rd1.code, rd1.body)
		c.Check(atomic.LoadInt32(&handlerRan) == 0, "business handler skipped on load error")
		mu.Lock()
		c.Check(len(reported) == 1 && errors.Is(reported[0], errCodecBoom), "ErrorHandler received the codec error: %v", reported)
		mu.Unlock()
		atomic.StoreInt32(&wD.failOpen, 0)
		rd2 := serve(hD, cD)
		c.Check(rd2.code == 200 && rd2.body == "BUSINESS", "retry after failure runs the handler")
		c.Check(wD.openCount() == 2, "failed group released; retry re-opened: %d", wD.openCount())
	})
}

// ---------------------------------------------------------------------------
// TestRequestIsolation: independent per-request caches and maps/byte slices,
// independent Put/Pop/Remove encoding, concurrent writes, Destroy, nested
// Enable single commit, buffered-body suppression on commit failure and
// cross-group non-blocking.
// ---------------------------------------------------------------------------

func TestRequestIsolation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		k1 := repKey(1)
		k2 := repKey(2)

		// Shared authenticated bytes are decoded independently per request.
		// The mutating member changes only its own []byte/map; the observing
		// member and later requests keep the original values.
		s := sessions.New(k1)
		wc := newTestCodec()
		s.Codec = wc
		s.Lifetime = time.Hour
		cookie := createCookie(c, s, "Ada", []byte{1, 2, 3})
		wc.resetCounts()

		bar := newBarrier(2)
		h := s.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			bar.wait()
			switch r.URL.Path {
			case "/mutate":
				b := s.GetBytes(r, "data")
				if len(b) == 3 {
					b[0] = 9
				}
				s.Put(r, "marker", "m1")
				fmt.Fprint(w, "mutated")
			case "/observe":
				b := s.GetBytes(r, "data")
				fmt.Fprintf(w, "data0=%d", b[0])
			default:
				fmt.Fprint(w, "noop")
			}
		}))
		rmCh := serveAsyncPath(h, cookie, "/mutate")
		c.Check(waitSig(c, bar.entered, "mutator parked"), "mutator in handler")
		roCh := serveAsyncPath(h, cookie, "/observe")
		c.Check(waitSig(c, bar.entered, "observer parked"), "observer in handler")
		bar.open()
		rm := waitResult(c, rmCh, "mutating member")
		ro := waitResult(c, roCh, "observing member")

		c.Check(rm.body == "mutated", "mutator body=%q", rm.body)
		c.Check(ro.body == "data0=1", "observer decoded an independent byte slice: %q", ro.body)
		c.Check(wc.openCount() == 1, "isolation pair shared one Open: %d", wc.openCount())
		c.Check(len(rm.cookies) == 1, "mutating request encoded its own cookie")
		c.Check(len(ro.cookies) == 0, "observing unmodified request sends no cookie")
		mb, err := decodeBlob(sessionCookieValue(rm), k1)
		c.Check(err == nil && mb != nil, "mutator cookie decodes")
		c.Check(mb.Data["marker"] == "m1", "own map mutation encoded")
		mdata, ok := mb.Data["data"].([]byte)
		c.Check(ok && bytes.Equal(mdata, []byte{9, 2, 3}), "own []byte mutation encoded: %v", mdata)
		again := servePath(h, cookie, "/observe")
		c.Check(again.body == "data0=1", "later request re-decodes original shared data: %q", again.body)

		// Sequential Put / Pop / Remove each encode the request's own cache
		// independently and preserve the absolute Expiry.
		sB := sessions.New(k1)
		wB := newTestCodec()
		sB.Codec = wB
		sB.Lifetime = 30 * time.Minute
		c0 := createCookie(c, sB, "Ada", []byte{1, 2, 3})
		b0, err := decodeBlob(c0, k1)
		c.Check(err == nil && b0 != nil, "starting blob decodes")
		wB.resetCounts()

		hPut := sB.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sB.Put(r, "name", "Grace")
			sB.Put(r, "extra", "x")
			fmt.Fprint(w, "put")
		}))
		rPut := serve(hPut, c0)
		c.Check(rPut.body == "put" && len(rPut.cookies) == 1, "Put response")
		cg := sessionCookieValue(rPut)
		bg, err := decodeBlob(cg, k1)
		c.Check(err == nil && bg != nil, "Put cookie decodes")
		c.Check(bg.Data["name"] == "Grace" && bg.Data["extra"] == "x", "Put values encoded")
		gdata, ok := bg.Data["data"].([]byte)
		c.Check(ok && bytes.Equal(gdata, []byte{1, 2, 3}), "Put preserves untouched bytes")
		c.Check(bg.Expiry.Equal(b0.Expiry), "Put preserves absolute Expiry")

		hPop := sB.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, sB.PopString(r, "name"))
		}))
		rPop := serve(hPop, cg)
		c.Check(rPop.body == "Grace", "Pop returns removed value: %q", rPop.body)
		cp := sessionCookieValue(rPop)
		bp, err := decodeBlob(cp, k1)
		c.Check(err == nil && bp != nil, "Pop cookie decodes")
		_, nameLeft := bp.Data["name"]
		c.Check(!nameLeft, "Pop removed name from encoded map")
		c.Check(bp.Data["extra"] == "x", "Pop preserves other keys")
		c.Check(bp.Expiry.Equal(b0.Expiry), "Pop preserves absolute Expiry")

		hRemove := sB.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sB.Remove(r, "data")
			fmt.Fprint(w, "removed")
		}))
		rRemove := serve(hRemove, cp)
		c.Check(rRemove.body == "removed", "Remove handler completes")
		cr := sessionCookieValue(rRemove)
		br, err := decodeBlob(cr, k1)
		c.Check(err == nil && br != nil, "Remove cookie decodes")
		_, dataLeft := br.Data["data"]
		c.Check(!dataLeft, "Remove deleted data")
		c.Check(br.Data["extra"] == "x", "Remove preserves other keys")
		c.Check(br.Expiry.Equal(b0.Expiry), "Remove preserves absolute Expiry")
		c.Check(wB.sealCount() == 3, "Put/Pop/Remove each encoded independently: seals=%d", wB.sealCount())

		hKeys := sB.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, strings.Join(sB.Keys(r), ","))
		}))
		rKeys := serve(hKeys, cr)
		c.Check(rKeys.code == 200 && rKeys.body == "extra", "Keys after removals=%q", rKeys.body)

		// Concurrent writes sharing one authentication group still encode
		// independent mutable maps; each response carries its own values.
		sC := sessions.New(k1)
		wC := newTestCodec()
		sC.Codec = wC
		cC0 := createCookie(c, sC, "base", nil)
		wC.resetCounts()
		barC := newBarrier(2)
		hC := sC.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			barC.wait()
			v := r.URL.Query().Get("v")
			sC.Put(r, "who", v)
			fmt.Fprint(w, v)
		}))
		waCh := serveAsyncPath(hC, cC0, "/?v=A")
		wbCh := serveAsyncPath(hC, cC0, "/?v=B")
		c.Check(waitSig(c, barC.entered, "write A parked"), "writer A in handler")
		c.Check(waitSig(c, barC.entered, "write B parked"), "writer B in handler")
		barC.open()
		rWA := waitResult(c, waCh, "concurrent write A")
		rWB := waitResult(c, wbCh, "concurrent write B")
		c.Check(rWA.body == "A" && rWB.body == "B", "concurrent write bodies")
		bWA, eWA := decodeBlob(sessionCookieValue(rWA), k1)
		bWB, eWB := decodeBlob(sessionCookieValue(rWB), k1)
		c.Check(eWA == nil && eWB == nil && bWA != nil && bWB != nil, "concurrent write cookies decode")
		c.Check(bWA.Data["who"] == "A" && bWB.Data["who"] == "B", "no shared mutable session map between writers")
		c.Check(wC.openCount() == 1, "concurrent writers share one Open: %d", wC.openCount())
		c.Check(wC.sealCount() == 2, "concurrent writers seal their own caches: %d", wC.sealCount())

		// Destroy still sends the deletion cookie and the handler runs fully.
		sD := sessions.New(k1)
		cD0 := createCookie(c, sD, "Ada", nil)
		hD := sD.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sD.Destroy(r)
			fmt.Fprint(w, "gone")
		}))
		rD := serve(hD, cD0)
		c.Check(rD.code == 200 && rD.body == "gone", "Destroy handler completes: code=%d body=%q", rD.code, rD.body)
		c.Check(len(rD.setCookie) == 1, "Destroy sends exactly one Set-Cookie")
		dh := rD.setCookie[0]
		c.Check(strings.HasPrefix(dh, "session=;"), "destroy cookie clears value: %q", dh)
		c.Check(strings.Contains(dh, "Max-Age=0"), "destroy cookie Max-Age=0: %q", dh)
		c.Check(strings.Contains(dh, "Expires=Thu, 01 Jan 1970 00:00:01 GMT"), "destroy cookie past Expires: %q", dh)
		c.Check(len(rD.cookies) == 1 && rD.cookies[0].MaxAge < 0, "parsed destroy cookie is expired (MaxAge=%d)", rD.cookies[0].MaxAge)

		// Same-instance nested Enable reuses the request cache and performs
		// exactly one commit / one cookie / one seal.
		sE := sessions.New(k1)
		wE := newTestCodec()
		sE.Codec = wE
		wE.resetCounts()
		innerWrite := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sE.Put(r, "nested", "yes")
			fmt.Fprint(w, "nested-body")
		})
		hE := sE.Enable(sE.Enable(sE.Enable(innerWrite)))
		rE := serve(hE, "")
		c.Check(rE.code == 200 && rE.body == "nested-body", "nested chain body not duplicated: %q", rE.body)
		c.Check(len(rE.setCookie) == 1, "nested chain commits one cookie: %d", len(rE.setCookie))
		c.Check(wE.sealCount() == 1, "nested chain seals once: %d", wE.sealCount())

		// Nested read through a rotation rekey is owned by the outer layer.
		sE2 := sessions.New(k1)
		wE2 := newTestCodec()
		sE2.Codec = wE2
		cE2 := createCookie(c, sE2, "Ada", nil)
		c.Check(sE2.RotateKeys(k2, k1) == nil, "rotation for nested read")
		wE2.resetCounts()
		hERead := sE2.Enable(sE2.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, sE2.GetString(r, "name"))
		})))
		rER := serve(hERead, cE2)
		c.Check(rER.body == "Ada", "nested read returns data: %q", rER.body)
		c.Check(len(rER.setCookie) == 1, "nested read registers one rekey cookie")
		c.Check(wE2.openCount() == 1 && wE2.sealCount() == 1, "outer layer owns group and commit: open=%d seal=%d", wE2.openCount(), wE2.sealCount())
		bE2, err := decodeBlob(sessionCookieValue(rER), k2)
		c.Check(err == nil && bE2 != nil && bE2.Data["name"] == "Ada", "nested rekey cookie valid under K2")

		// A commit-time codec failure must route to ErrorHandler and must
		// not flush the business body buffered by the middleware.
		sF := sessions.New(k1)
		wF := newTestCodec()
		atomic.StoreInt32(&wF.failSeal, 1)
		sF.Codec = wF
		var gotErr error
		sF.ErrorHandler = func(rw http.ResponseWriter, req *http.Request, err error) {
			gotErr = err
			rw.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(rw, "ERROR-PAGE")
		}
		hF := sF.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, "BUSINESS-BODY")
			sF.Put(r, "x", "y")
		}))
		rF := serve(hF, "")
		c.Check(rF.code == 500, "commit failure yields 500, got %d", rF.code)
		c.Check(rF.body == "ERROR-PAGE", "ErrorHandler owns the response: %q", rF.body)
		c.Check(!strings.Contains(rF.body, "BUSINESS-BODY"), "buffered business body suppressed on commit failure")
		c.Check(errors.Is(gotErr, errCodecBoom), "commit error reaches ErrorHandler: %v", gotErr)

		// A blocked authentication in one group must not stall another group
		// (no global lock across codec calls).
		sG := sessions.New(k1)
		wG := newTestCodec()
		sG.Codec = wG
		sG.Lifetime = time.Hour
		ca := createCookie(c, sG, "Ada", nil)
		cb := createCookie(c, sG, "Bob", nil)
		wG.resetCounts()
		wG.blockOpenToken = ca
		wG.openEntered = make(chan struct{}, 1)
		wG.openRelease = make(chan struct{})
		hG := sG.Enable(nameHandler(sG))
		chA := serveAsync(hG, ca)
		c.Check(waitSig(c, wG.openEntered, "group A Open blocked"), "group A blocked")
		chB := serveAsync(hG, cb)
		rGB := waitResult(c, chB, "independent group B")
		c.Check(rGB.code == 200 && rGB.body == "Bob", "other group completes while A is blocked: %q", rGB.body)
		close(wG.openRelease)
		rGA := waitResult(c, chA, "blocked group A")
		c.Check(rGA.code == 200 && rGA.body == "Ada", "blocked group A completes after release: %q", rGA.body)
		c.Check(wG.openCount() == 2, "both groups authenticated independently: opens=%d", wG.openCount())
	})
}
