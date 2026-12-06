package tasksupport

import (
	"bytes"
	"encoding/gob"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"sync"
	"testing"
	"time"

	"github.com/golangcollege/sessions"
	"github.com/golangcollege/sessions/task_support/taskcheck"
)

// countingCodec delegates every operation to the real SecretboxCodec while
// counting calls and optionally blocking or failing them to pin interleavings.
type countingCodec struct {
	inner sessions.TokenCodec

	mu       sync.Mutex
	opens    int
	seals    int
	openHook func(token string)
	sealHook func()
	openErr  func(token string) error
	sealErr  func(plain []byte, key [32]byte) error
}

func newCountingCodec() *countingCodec {
	return &countingCodec{inner: sessions.SecretboxCodec{}}
}

func (c *countingCodec) Open(token string, keys [][32]byte) ([]byte, int, error) {
	c.mu.Lock()
	c.opens++
	hook := c.openHook
	fail := c.openErr
	c.mu.Unlock()

	if hook != nil {
		hook(token)
	}
	if fail != nil {
		if err := fail(token); err != nil {
			return nil, -1, err
		}
	}
	return c.inner.Open(token, keys)
}

func (c *countingCodec) Seal(plain []byte, key [32]byte) (string, error) {
	c.mu.Lock()
	c.seals++
	hook := c.sealHook
	fail := c.sealErr
	c.mu.Unlock()

	if hook != nil {
		hook()
	}
	if fail != nil {
		if err := fail(plain, key); err != nil {
			return "", err
		}
	}
	return c.inner.Seal(plain, key)
}

func (c *countingCodec) counts() (opens, seals int) {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.opens, c.seals
}

func (c *countingCodec) resetCounts() {
	c.mu.Lock()
	c.opens, c.seals = 0, 0
	c.mu.Unlock()
}

func (c *countingCodec) setOpenHook(f func(string)) {
	c.mu.Lock()
	c.openHook = f
	c.mu.Unlock()
}

func (c *countingCodec) setSealHook(f func()) {
	c.mu.Lock()
	c.sealHook = f
	c.mu.Unlock()
}

func (c *countingCodec) clearHooks() {
	c.mu.Lock()
	c.openHook, c.sealHook, c.openErr, c.sealErr = nil, nil, nil, nil
	c.mu.Unlock()
}

func (c *countingCodec) setOpenErr(f func(string) error) {
	c.mu.Lock()
	c.openErr = f
	c.mu.Unlock()
}

func (c *countingCodec) setSealErr(f func([]byte, [32]byte) error) {
	c.mu.Lock()
	c.sealErr = f
	c.mu.Unlock()
}

type sessionState struct {
	Data   map[string]interface{}
	Expiry time.Time
}

func key32(b []byte) (k [32]byte) {
	copy(k[:], b)
	return k
}

func sealState(t *testing.T, st sessionState, key [32]byte) string {
	t.Helper()
	var b bytes.Buffer
	if err := gob.NewEncoder(&b).Encode(&st); err != nil {
		t.Fatalf("encode state: %v", err)
	}
	token, err := sessions.SecretboxCodec{}.Seal(b.Bytes(), key)
	if err != nil {
		t.Fatalf("seal state: %v", err)
	}
	return token
}

func openState(t *testing.T, token string, key [32]byte) (sessionState, bool) {
	t.Helper()
	plain, _, err := sessions.SecretboxCodec{}.Open(token, [][32]byte{key})
	if err != nil {
		return sessionState{}, false
	}
	var st sessionState
	if err := gob.NewDecoder(bytes.NewReader(plain)).Decode(&st); err != nil {
		return sessionState{}, false
	}
	return st, true
}

func performRequest(h http.Handler, cookie string, header map[string]string) *httptest.ResponseRecorder {
	req := httptest.NewRequest("GET", "/", nil)
	if cookie != "" {
		req.AddCookie(&http.Cookie{Name: "session", Value: cookie})
	}
	for k, v := range header {
		req.Header.Set(k, v)
	}
	rr := httptest.NewRecorder()
	h.ServeHTTP(rr, req)
	return rr
}

func startRequest(h http.Handler, cookie string, header map[string]string) <-chan *httptest.ResponseRecorder {
	ch := make(chan *httptest.ResponseRecorder, 1)
	go func() { ch <- performRequest(h, cookie, header) }()
	return ch
}

func waitChan(t *testing.T, ch <-chan struct{}, what string) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(5 * time.Second):
		t.Fatalf("timeout waiting for %s", what)
	}
}

func waitResult(t *testing.T, ch <-chan *httptest.ResponseRecorder, what string) *httptest.ResponseRecorder {
	t.Helper()
	select {
	case rr := <-ch:
		return rr
	case <-time.After(5 * time.Second):
		t.Fatalf("timeout waiting for %s", what)
		return nil
	}
}

func sessionCookieOf(rr *httptest.ResponseRecorder) *http.Cookie {
	for _, cookie := range rr.Result().Cookies() {
		if cookie.Name == "session" {
			return cookie
		}
	}
	return nil
}

func sessionCookiesOf(rr *httptest.ResponseRecorder) []*http.Cookie {
	var out []*http.Cookie
	for _, cookie := range rr.Result().Cookies() {
		if cookie.Name == "session" {
			out = append(out, cookie)
		}
	}
	return out
}

func TestKeyPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		keyA := key32(bytes.Repeat([]byte{0x11}, 32))
		keyB := key32(bytes.Repeat([]byte{0x22}, 32))
		expiry := time.Now().UTC().Add(90 * time.Second)

		stateA := sessionState{
			Data:   map[string]interface{}{"name": "Ada", "data": []byte{1, 2, 3}},
			Expiry: expiry,
		}
		cookieA := sealState(t, stateA, keyA)
		cookieB := sealState(t, stateA, keyB)

		read := func(s *sessions.Session) http.Handler {
			return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if name := s.GetString(r, "name"); name != "" {
					fmt.Fprint(w, name)
				} else {
					fmt.Fprint(w, "EMPTY")
				}
			})
		}

		// New still accepts static old keys: this exchange must keep working.
		legacy := sessions.New(keyB[:], keyA[:])
		legacy.Codec = newCountingCodec()
		rr := performRequest(legacy.Enable(read(legacy)), cookieA, nil)
		c.Check(rr.Body.String() == "Ada", "New with old keys must read a cookie sealed by the old key, got %q", rr.Body.String())

		cc := newCountingCodec()
		s := sessions.New(keyA[:])
		s.Codec = cc

		// Invalid key lengths fail without changing published state.
		for _, bad := range [][]byte{nil, {}, bytes.Repeat([]byte{1}, 31), bytes.Repeat([]byte{1}, 33)} {
			c.Check(s.RotateKeys(bad) != nil, "RotateKeys accepted a %d-byte primary key", len(bad))
		}
		c.Check(s.RotateKeys(keyB[:], bytes.Repeat([]byte{4}, 31)) != nil, "RotateKeys accepted a 31-byte old key")

		// State must still be the original single-key generation.
		rr = performRequest(s.Enable(read(s)), cookieA, nil)
		c.Check(rr.Body.String() == "Ada", "failed RotateKeys changed published state; cookie A read gave %q", rr.Body.String())
		rr = performRequest(s.Enable(read(s)), cookieB, nil)
		c.Check(rr.Body.String() == "EMPTY", "failed RotateKeys published key B; read gave %q", rr.Body.String())

		// A successful rotation accepts old keys and seals new cookies under the primary.
		c.Check(s.RotateKeys(keyB[:], keyA[:]) == nil, "valid RotateKeys returned an error")
		rr = performRequest(s.Enable(read(s)), cookieA, nil)
		c.Check(rr.Body.String() == "Ada", "rotated session must read old cookie, got %q", rr.Body.String())

		sealHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			s.Put(r, "written", "value")
			fmt.Fprint(w, "sealed")
		})
		rr = performRequest(s.Enable(sealHandler), "", nil)
		written := sessionCookieOf(rr)
		if written == nil {
			c.Check(false, "modified response did not set a cookie")
		} else {
			if st, ok := openState(t, written.Value, keyB); ok {
				c.Check(st.Data["written"] == "value", "new cookie did not decode with primary key: %v", st.Data)
			} else {
				c.Check(false, "new cookie did not decode with primary key")
			}
		}

		// Inputs are copied: mutating caller slices afterwards must not affect service.
		prim := bytes.Repeat([]byte{0x22}, 32)
		old := bytes.Repeat([]byte{0x11}, 32)
		c.Check(s.RotateKeys(prim, old) == nil, "RotateKeys with copied inputs failed")
		prim[0] ^= 0xff
		old[0] ^= 0xff
		var mutatedPrim, mutatedOld [32]byte
		copy(mutatedPrim[:], prim)
		copy(mutatedOld[:], old)

		rr = performRequest(s.Enable(read(s)), cookieA, nil)
		c.Check(rr.Body.String() == "Ada", "mutating old key slice affected service, read gave %q", rr.Body.String())

		rr = performRequest(s.Enable(sealHandler), "", nil)
		written = sessionCookieOf(rr)
		if written == nil {
			c.Check(false, "modified response after slice mutation did not set a cookie")
		} else {
			_, okPrimary := openState(t, written.Value, keyB)
			_, okMutated := openState(t, written.Value, mutatedPrim)
			_, okOld := openState(t, written.Value, mutatedOld)
			c.Check(okPrimary && !okMutated && !okOld, "sealed cookie depended on caller-owned key slices (primary=%v mutated=%v old=%v)", okPrimary, okMutated, okOld)
		}

		// Unknown, corrupt and expired cookies keep producing an empty session.
		corrupt := "%not-a-token%"
		expired := sealState(t, sessionState{Data: map[string]interface{}{"name": "Dead"}, Expiry: time.Now().UTC().Add(-time.Minute)}, keyA)
		for _, tok := range []string{corrupt, expired} {
			rr = performRequest(s.Enable(read(s)), tok, nil)
			c.Check(rr.Code == http.StatusOK && rr.Body.String() == "EMPTY", "invalid cookie %q produced code=%d body=%q (expected empty session, no error)", tok, rr.Code, rr.Body.String())
		}
		rr = performRequest(s.Enable(read(s)), "", nil)
		c.Check(rr.Code == http.StatusOK && rr.Body.String() == "EMPTY", "missing cookie produced code=%d body=%q", rr.Code, rr.Body.String())

		// Retiring a key makes new requests with that cookie empty again.
		c.Check(s.RotateKeys(keyB[:]) == nil, "RotateKeys dropping the old key failed")
		rr = performRequest(s.Enable(read(s)), cookieA, nil)
		c.Check(rr.Code == http.StatusOK && rr.Body.String() == "EMPTY", "retired key cookie produced code=%d body=%q", rr.Code, rr.Body.String())

		// Retiring a key makes new requests with that cookie empty again.
		c.Check(s.RotateKeys(keyB[:]) == nil, "RotateKeys dropping the old key failed")
		rr = performRequest(s.Enable(read(s)), cookieA, nil)
		c.Check(rr.Code == http.StatusOK && rr.Body.String() == "EMPTY", "retired key cookie produced code=%d body=%q", rr.Code, rr.Body.String())

		// In-flight requests finish on their old snapshot; new requests use the
		// new snapshot and never borrow an old generation's authentication.
		keyD := key32(bytes.Repeat([]byte{0x44}, 32))
		s2 := sessions.New(keyA[:])
		cc2 := newCountingCodec()
		s2.Codec = cc2
		gate := make(chan struct{})
		entered := make(chan struct{}, 1)
		inflight := s2.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered <- struct{}{}
			<-gate
			fmt.Fprint(w, s2.GetString(r, "name"))
		}))
		first := startRequest(inflight, cookieA, nil)
		waitChan(t, entered, "in-flight request entering handler")

		c.Check(s2.RotateKeys(keyD[:]) == nil, "RotateKeys while request in flight failed")
		second := performRequest(s2.Enable(read(s2)), cookieA, nil)
		c.Check(second.Body.String() == "EMPTY", "new request reused old generation auth; body=%q", second.Body.String())

		close(gate)
		rr = waitResult(t, first, "in-flight request")
		c.Check(rr.Body.String() == "Ada", "in-flight request lost its old snapshot; body=%q", rr.Body.String())

		opens, _ := cc2.counts()
		c.Check(opens == 2, "new generation must authenticate again, Open calls=%d", opens)
	})
}

func TestRequestGroups(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		key := key32(bytes.Repeat([]byte{0x51}, 32))
		expiry := time.Now().UTC().Add(90 * time.Second)
		state := sessionState{Data: map[string]interface{}{"name": "Ada", "data": []byte{1, 2, 3}}, Expiry: expiry}
		cookie := sealState(t, state, key)

		// Same cookie, first already decrypted and inside its handler.
		cc := newCountingCodec()
		s := sessions.New(key[:])
		s.Codec = cc
		gate := make(chan struct{})
		entered := make(chan string, 4)
		h := s.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered <- r.Header.Get("X-Req")
			<-gate
			fmt.Fprint(w, s.GetString(r, "name"))
		}))

		first := startRequest(h, cookie, map[string]string{"X-Req": "1"})
		waitChan(t, resultChan(entered), "first handler")
		opens, _ := cc.counts()
		c.Check(opens == 1, "first request performed %d Opens, expected 1", opens)

		second := startRequest(h, cookie, map[string]string{"X-Req": "2"})
		waitChan(t, resultChan2(entered), "second handler")
		opens, _ = cc.counts()
		c.Check(opens == 1, "late same-generation request performed another Open (opens=%d)", opens)

		close(gate)
		rr1 := waitResult(t, first, "first grouped request")
		rr2 := waitResult(t, second, "second grouped request")
		c.Check(rr1.Body.String() == "Ada" && rr2.Body.String() == "Ada", "both handlers must run fully: %q / %q", rr1.Body.String(), rr2.Body.String())

		// Last member left: the record is released and the same cookie re-authenticates.
		later := startRequest(h, cookie, map[string]string{"X-Req": "3"})
		rr3 := waitResult(t, later, "later request")
		opensAfter, _ := cc.counts()
		c.Check(opensAfter == opens+1, "after the last member left the same cookie must re-authenticate (opens=%d)", opensAfter-opens)
		c.Check(rr3.Body.String() == "Ada", "re-read after group teardown gave %q", rr3.Body.String())

		// A request that joins after the leader finished decrypting but while
		// the leader is still inside its handler shares the same result and,
		// on a read-only reissue, the same Seal.
		ccLate := newCountingCodec()
		latePrimary := key32(bytes.Repeat([]byte{0x59}, 32))
		sLate := sessions.New(latePrimary[:], key[:])
		sLate.Codec = ccLate
		lateEntered := make(chan struct{}, 2)
		lateGate := make(chan struct{})
		hLate := sLate.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			lateEntered <- struct{}{}
			<-lateGate
			fmt.Fprint(w, sLate.GetString(r, "name"))
		}))
		leader := startRequest(hLate, cookie, nil)
		waitForClosed(t, lateEntered, "late-group leader handler")
		opensLate, sealsLate := ccLate.counts()
		c.Check(opensLate == 1 && sealsLate == 0, "leader completed auth: opens=%d seals=%d", opensLate, sealsLate)
		follower := startRequest(hLate, cookie, nil)
		waitForClosed(t, lateEntered, "late-group follower handler")
		opensLate, sealsLate = ccLate.counts()
		c.Check(opensLate == 1, "follower after decrypt performed another Open (opens=%d)", opensLate)
		close(lateGate)
		rrLeader := waitResult(t, leader, "late leader")
		rrFollower := waitResult(t, follower, "late follower")
		c.Check(rrLeader.Body.String() == "Ada" && rrFollower.Body.String() == "Ada", "late group bodies: %q / %q", rrLeader.Body.String(), rrFollower.Body.String())
		leaderCookie := sessionCookieOf(rrLeader)
		followerCookie := sessionCookieOf(rrFollower)
		c.Check(leaderCookie != nil && followerCookie != nil && leaderCookie.Value == followerCookie.Value, "late joiners did not share the read-only reissue")
		_, sealsLate = ccLate.counts()
		c.Check(sealsLate == 1, "late group used %d seals, expected one shared seal", sealsLate)

		// Different cookie does not merge with an in-flight group.
		cc2 := newCountingCodec()
		s2 := sessions.New(key[:])
		s2.Codec = cc2
		otherCookie := sealState(t, sessionState{Data: map[string]interface{}{"name": "Bob"}, Expiry: expiry}, key)
		gate2 := make(chan struct{})
		entered2 := make(chan string, 4)
		h2 := s2.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered2 <- r.Header.Get("X-Req")
			<-gate2
			fmt.Fprint(w, s2.GetString(r, "name"))
		}))
		a := startRequest(h2, cookie, map[string]string{"X-Req": "a"})
		waitChan(t, resultChan(entered2), "cookie A handler")
		opens2, _ := cc2.counts()
		c.Check(opens2 == 1, "different-cookie baseline opens=%d", opens2)
		b := startRequest(h2, otherCookie, map[string]string{"X-Req": "b"})
		waitChan(t, resultChan2(entered2), "cookie B handler")
		opens2, _ = cc2.counts()
		c.Check(opens2 == 2, "different cookie must not share authentication (opens=%d)", opens2)
		close(gate2)
		rrA := waitResult(t, a, "cookie A")
		rrB := waitResult(t, b, "cookie B")
		c.Check(rrA.Body.String() == "Ada" && rrB.Body.String() == "Bob", "distinct cookies must keep distinct data: %q / %q", rrA.Body.String(), rrB.Body.String())

		// Different Session instances do not merge, even with identical cookies.
		sharedCodec := newCountingCodec()
		sx := sessions.New(key[:])
		sx.Codec = sharedCodec
		sy := sessions.New(key[:])
		sy.Codec = sharedCodec
		gate3 := make(chan struct{})
		entered3 := make(chan string, 4)
		hx := sx.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered3 <- "x"
			<-gate3
			fmt.Fprint(w, sx.GetString(r, "name"))
		}))
		hy := sy.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered3 <- "y"
			<-gate3
			fmt.Fprint(w, sy.GetString(r, "name"))
		}))
		x := startRequest(hx, cookie, nil)
		waitChan(t, resultChan(entered3), "session X handler")
		opensX, _ := sharedCodec.counts()
		y := startRequest(hy, cookie, nil)
		waitChan(t, resultChan(entered3), "session Y handler")
		opensXY, _ := sharedCodec.counts()
		c.Check(opensX == 1 && opensXY == 2, "different Session instances shared authentication (opens=%d)", opensXY)
		close(gate3)
		waitResult(t, x, "session X")
		waitResult(t, y, "session Y")

		// Different generations do not merge: an in-flight old request keeps its
		// snapshot while the new generation authenticates from scratch.
		cc3 := newCountingCodec()
		s3 := sessions.New(key[:])
		s3.Codec = cc3
		gate4 := make(chan struct{})
		entered4 := make(chan string, 4)
		h3 := s3.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered4 <- "old"
			<-gate4
			fmt.Fprint(w, s3.GetString(r, "name"))
		}))
		old := startRequest(h3, cookie, nil)
		waitChan(t, resultChan(entered4), "old generation handler")
		opens3, _ := cc3.counts()
		c.Check(opens3 == 1, "old generation baseline opens=%d", opens3)

		newKey := key32(bytes.Repeat([]byte{0x52}, 32))
		c.Check(s3.RotateKeys(newKey[:]) == nil, "RotateKeys failed")
		empty := s3.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered4 <- "new"
			<-gate4
			fmt.Fprint(w, s3.GetString(r, "name"))
		}))
		newReq := startRequest(empty, cookie, nil)
		waitChan(t, resultChan(entered4), "new generation handler")
		opens3, _ = cc3.counts()
		c.Check(opens3 == 2, "different generation must not share authentication (opens=%d)", opens3)
		close(gate4)
		oldRR := waitResult(t, old, "old generation request")
		newRR := waitResult(t, newReq, "new generation request")
		c.Check(oldRR.Body.String() == "Ada", "old snapshot request gave %q", oldRR.Body.String())
		c.Check(newRR.Body.String() == "", "new generation must not use old authentication; body=%q", newRR.Body.String())

		// An application authentication error affects only that request and is not
		// cached: the next request with the same cookie retries.
		cc4 := newCountingCodec()
		s4 := sessions.New(key[:])
		s4.Codec = cc4
		s4.ErrorHandler = func(w http.ResponseWriter, r *http.Request, err error) {
			w.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(w, "AUTH_ERROR")
		}
		var failOnce sync.Once
		cc4.setOpenErr(func(token string) error {
			failed := false
			failOnce.Do(func() { failed = true })
			if failed && token == cookie {
				return errors.New("synthetic codec failure")
			}
			return nil
		})
		h4 := s4.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, s4.GetString(r, "name"))
		}))
		errRR := performRequest(h4, cookie, nil)
		c.Check(errRR.Code == http.StatusInternalServerError && errRR.Body.String() == "AUTH_ERROR", "auth error did not use ErrorHandler: code=%d body=%q", errRR.Code, errRR.Body.String())
		cc4.setOpenErr(nil)
		okRR := performRequest(h4, cookie, nil)
		c.Check(okRR.Body.String() == "Ada", "failed authentication was cached; retry gave %q", okRR.Body.String())
		opens4, _ := cc4.counts()
		c.Check(opens4 == 2, "failed authentication must be retried, opens=%d", opens4)

		// A blocked authentication must not block other groups or RotateKeys.
		cc5 := newCountingCodec()
		s5 := sessions.New(key[:])
		s5.Codec = cc5
		blocked := sealState(t, sessionState{Data: map[string]interface{}{"name": "Slow"}, Expiry: expiry}, key)
		openEntered := make(chan struct{}, 1)
		releaseOpen := make(chan struct{})
		cc5.setOpenHook(func(token string) {
			if token == blocked {
				openEntered <- struct{}{}
				<-releaseOpen
			}
		})
		h5 := s5.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, s5.GetString(r, "name"))
		}))
		slow := startRequest(h5, blocked, nil)
		waitForClosed(t, openEntered, "blocked authentication")
		free := performRequest(h5, cookie, nil)
		c.Check(free.Body.String() == "Ada", "blocked group prevented another group: body=%q", free.Body.String())

		rotateDone := make(chan struct{})
		go func() {
			next := key32(bytes.Repeat([]byte{0x53}, 32))
			_ = s5.RotateKeys(next[:], key[:])
			close(rotateDone)
		}()
		waitForClosed(t, rotateDone, "RotateKeys while authentication blocked")

		close(releaseOpen)
		slowRR := waitResult(t, slow, "blocked authentication request")
		c.Check(slowRR.Body.String() == "Slow", "blocked request gave %q", slowRR.Body.String())
	})
}

func resultChan(ch chan string) chan struct{} {
	out := make(chan struct{}, 1)
	go func() {
		<-ch
		out <- struct{}{}
	}()
	return out
}

func resultChan2(ch chan string) chan struct{} {
	out := make(chan struct{}, 1)
	go func() {
		<-ch
		out <- struct{}{}
	}()
	return out
}

func TestResponseRekey(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		kOld := key32(bytes.Repeat([]byte{0x61}, 32))
		kMid := key32(bytes.Repeat([]byte{0x62}, 32))
		kNew := key32(bytes.Repeat([]byte{0x63}, 32))
		expiry := time.Now().UTC().Add(90 * time.Second)
		state := sessionState{Data: map[string]interface{}{"name": "Ada", "data": []byte{1, 2, 3}}, Expiry: expiry}
		oldCookie := sealState(t, state, kOld)
		expectedExpires := time.Unix(expiry.Unix()+1, 0)

		// A read-only request authenticated with an old key is reissued under the
		// primary key without renewing the session.
		cc := newCountingCodec()
		s := sessions.New(kMid[:], kOld[:])
		s.Codec = cc
		read := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, s.GetString(r, "name"))
		})
		rr := performRequest(s.Enable(read), oldCookie, nil)
		c.Check(rr.Body.String() == "Ada", "read-only old-key request body=%q", rr.Body.String())
		cookies := sessionCookiesOf(rr)
		c.Check(len(cookies) == 1, "old-key read must reissue exactly one cookie, got %d", len(cookies))
		if len(cookies) == 1 {
			reissued := cookies[0]
			st, ok := openState(t, reissued.Value, kMid)
			c.Check(ok, "reissued cookie did not decode with current primary key")
			c.Check(ok && st.Data["name"] == "Ada", "reissued cookie lost data: %v", st.Data)
			c.Check(ok && st.Expiry.Equal(expiry), "reissued cookie changed absolute expiry: %v vs %v", st.Expiry, expiry)
			c.Check(reissued.Expires.Equal(expectedExpires), "reissued Expires=%v expected %v", reissued.Expires, expectedExpires)
			c.Check(reissued.MaxAge > 60 && reissued.MaxAge <= 92, "reissued MaxAge=%d does not reflect the remaining lifetime", reissued.MaxAge)
			c.Check(reissued.Path == "/" && reissued.HttpOnly && reissued.SameSite == http.SameSiteLaxMode && !reissued.Secure, "reissued cookie attributes changed: %+v", reissued)
		}
		seals := mustSeals(c, cc)
		c.Check(seals == 1, "singleton reissue used %d seals, expected 1", seals)

		// Requests that hit the primary key do not reissue unless the primary
		// changed before commit.
		ccPrimary := newCountingCodec()
		sPrimary := sessions.New(kOld[:])
		sPrimary.Codec = ccPrimary
		rr = performRequest(sPrimary.Enable(read), oldCookie, nil)
		c.Check(len(sessionCookiesOf(rr)) == 0, "primary-key read unexpectedly reissued a cookie")
		_, seals = ccPrimary.counts()
		c.Check(seals == 0, "primary-key read sealed %d times", seals)

		// Primary hit, then the primary changes while the handler is running: the
		// response must be reissued under the new primary.
		gate := make(chan struct{})
		entered := make(chan struct{}, 1)
		blocking := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered <- struct{}{}
			<-gate
			fmt.Fprint(w, sPrimary.GetString(r, "name"))
		})
		pending := startRequest(sPrimary.Enable(blocking), oldCookie, nil)
		waitChan(t, entered, "primary-hit handler")
		c.Check(sPrimary.RotateKeys(kMid[:], kOld[:]) == nil, "RotateKeys failed")
		close(gate)
		rr = waitResult(t, pending, "primary-hit request")
		cookies = sessionCookiesOf(rr)
		c.Check(len(cookies) == 1, "read that hit the old primary must be reissued, got %d cookies", len(cookies))
		if len(cookies) == 1 {
			st, ok := openState(t, cookies[0].Value, kMid)
			c.Check(ok && st.Expiry.Equal(expiry), "primary-change reissue not under new key or changed expiry (ok=%v)", ok)
		}

		// Two concurrent read-only requests in one group use one shared Seal in
		// the same write generation and receive the same cookie value.
		ccShared := newCountingCodec()
		sShared := sessions.New(kMid[:], kOld[:])
		sShared.Codec = ccShared
		gate1 := make(chan struct{})
		gate2 := make(chan struct{})
		entered1 := make(chan struct{}, 1)
		entered2 := make(chan struct{}, 1)
		h1 := sShared.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered1 <- struct{}{}
			<-gate1
			fmt.Fprint(w, sShared.GetString(r, "name"))
		}))
		h2 := sShared.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered2 <- struct{}{}
			<-gate2
			fmt.Fprint(w, sShared.GetString(r, "name"))
		}))
		sealStarted := make(chan struct{}, 1)
		sealGate := make(chan struct{})
		var sealOnce sync.Once
		ccShared.setSealHook(func() {
			sealOnce.Do(func() {
				sealStarted <- struct{}{}
				<-sealGate
			})
		})

		ra := startRequest(h1, oldCookie, nil)
		waitChan(t, entered1, "shared request A handler")
		rb := startRequest(h2, oldCookie, nil)
		waitChan(t, entered2, "shared request B handler")

		close(gate1)
		waitChan(t, sealStarted, "first shared Seal")
		close(gate2)
		close(sealGate)

		rrA := waitResult(t, ra, "shared request A")
		rrB := waitResult(t, rb, "shared request B")
		cookiesA := sessionCookiesOf(rrA)
		cookiesB := sessionCookiesOf(rrB)
		c.Check(len(cookiesA) == 1 && len(cookiesB) == 1, "both shared readers must reissue a cookie, got %d and %d", len(cookiesA), len(cookiesB))
		if len(cookiesA) == 1 && len(cookiesB) == 1 {
			c.Check(cookiesA[0].Value == cookiesB[0].Value, "shared readers received different cookie values")
			_, okA := openState(t, cookiesA[0].Value, kMid)
			_, okB := openState(t, cookiesB[0].Value, kMid)
			c.Check(okA && okB, "shared cookie did not decode with the primary key")
		}
		_, sharedSeals := ccShared.counts()
		c.Check(sharedSeals == 1, "shared readers in one write generation used %d seals, expected 1", sharedSeals)

		// A rotation published while a Seal is in flight must not let the old
		// result reach the response; the response is re-sealed under the newest
		// generation. RotateKeys must not wait for the blocked Seal.
		ccRot := newCountingCodec()
		sRot := sessions.New(kMid[:], kOld[:])
		sRot.Codec = ccRot
		rotSealStarted := make(chan struct{}, 1)
		rotSealGate := make(chan struct{})
		var rotOnce sync.Once
		ccRot.setSealHook(func() {
			rotOnce.Do(func() {
				rotSealStarted <- struct{}{}
				<-rotSealGate
			})
		})
		rotHandler := sRot.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, sRot.GetString(r, "name"))
		}))
		rotReq := startRequest(rotHandler, oldCookie, nil)
		waitChan(t, rotSealStarted, "blocked Seal before rotation")
		rotateDone := make(chan struct{})
		go func() {
			_ = sRot.RotateKeys(kNew[:], kMid[:], kOld[:])
			close(rotateDone)
		}()
		waitChan(t, rotateDone, "RotateKeys during blocked Seal")
		close(rotSealGate)
		rotRR := waitResult(t, rotReq, "rotation-during-seal request")
		rotCookies := sessionCookiesOf(rotRR)
		c.Check(len(rotCookies) == 1, "rotation-during-seal response carried %d cookies, expected 1", len(rotCookies))
		if len(rotCookies) == 1 {
			st, ok := openState(t, rotCookies[0].Value, kNew)
			c.Check(ok && st.Data["name"] == "Ada" && st.Expiry.Equal(expiry), "re-sealed cookie not valid under newest key (ok=%v data=%v)", ok, st.Data)
		}
		_, rotSeals := ccRot.counts()
		c.Check(rotSeals == 2, "blocked-then-rotated seal used %d seals, expected 2", rotSeals)
		c.Check(rotRR.Body.String() == "Ada", "rotation-during-seal body=%q", rotRR.Body.String())

		// A modified request checks the generation at registration too and re-seals
		// its own value when a newer generation appears mid-Seal.
		ccMod := newCountingCodec()
		sMod := sessions.New(kMid[:], kOld[:])
		sMod.Codec = ccMod
		modSealStarted := make(chan struct{}, 1)
		modSealGate := make(chan struct{})
		var modOnce sync.Once
		ccMod.setSealHook(func() {
			modOnce.Do(func() {
				modSealStarted <- struct{}{}
				<-modSealGate
			})
		})
		modHandler := sMod.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sMod.Put(r, "name", "Grace")
			fmt.Fprint(w, "edited")
		}))
		modReq := startRequest(modHandler, oldCookie, nil)
		waitChan(t, modSealStarted, "blocked modified Seal")
		rotateModDone := make(chan struct{})
		go func() {
			_ = sMod.RotateKeys(kNew[:], kMid[:], kOld[:])
			close(rotateModDone)
		}()
		waitChan(t, rotateModDone, "RotateKeys during modified Seal")
		close(modSealGate)
		modRR := waitResult(t, modReq, "modified rotation-during-seal request")
		modCookies := sessionCookiesOf(modRR)
		c.Check(len(modCookies) == 1, "modified rotation response carried %d cookies, expected 1", len(modCookies))
		if len(modCookies) == 1 {
			st, ok := openState(t, modCookies[0].Value, kNew)
			c.Check(ok && st.Data["name"] == "Grace" && st.Expiry.Equal(expiry), "modified re-seal lost own value or expiry: ok=%v data=%v", ok, st.Data)
		}
		_, modSeals := ccMod.counts()
		c.Check(modSeals == 2, "modified rotation-during-seal used %d seals, expected 2", modSeals)
	})
}

func mustSeals(c *taskcheck.C, cc *countingCodec) int {
	_, seals := cc.counts()
	return seals
}

func TestRequestIsolation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		key := key32(bytes.Repeat([]byte{0x71}, 32))
		newKey := key32(bytes.Repeat([]byte{0x72}, 32))
		expiry := time.Now().UTC().Add(90 * time.Second)
		state := sessionState{Data: map[string]interface{}{"name": "Ada", "data": []byte{1, 2, 3}}, Expiry: expiry}
		cookie := sealState(t, state, key)

		// Each read-only request decodes its own map, including its own []byte.
		ccRead := newCountingCodec()
		sRead := sessions.New(key[:])
		sRead.Codec = ccRead
		mutated := make(chan struct{})
		gate := make(chan struct{})
		hMutate := sRead.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			b := sRead.GetBytes(r, "data")
			b[0] = 9
			close(mutated)
			<-gate
			fmt.Fprint(w, "mutated")
		}))
		hObserve := sRead.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			<-mutated
			fmt.Fprint(w, sRead.GetBytes(r, "data")[0])
		}))
		reqMutate := startRequest(hMutate, cookie, nil)
		waitForClosed(t, mutated, "mutating handler")
		reqObserve := startRequest(hObserve, cookie, nil)
		rrObserve := waitResult(t, reqObserve, "observing request")
		c.Check(rrObserve.Body.String() == "1", "requests shared a mutable []byte: observer saw %q", rrObserve.Body.String())
		close(gate)
		rrMutate := waitResult(t, reqMutate, "mutating request")
		c.Check(rrMutate.Body.String() == "mutated", "mutating handler did not run fully")
		opens, seals := ccRead.counts()
		c.Check(opens == 1, "read-only isolation used %d Opens, expected 1", opens)
		c.Check(seals == 0, "read-only isolation unexpectedly sealed %d times", seals)

		// Modified requests encode their own values independently and do not
		// reuse the read-only ciphertext.
		ccWrite := newCountingCodec()
		sWrite := sessions.New(key[:])
		sWrite.Codec = ccWrite
		writeGate := make(chan struct{})
		entered := make(chan string, 4)
		hWrite := sWrite.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			entered <- r.Header.Get("X-Writer")
			<-writeGate
			switch r.Header.Get("X-Writer") {
			case "grace":
				b := sWrite.GetBytes(r, "data")
				b[0] = 9
				sWrite.Put(r, "name", "Grace")
				fmt.Fprint(w, "grace")
			case "bob":
				sWrite.Put(r, "name", "Bob")
				fmt.Fprint(w, "bob")
			}
		}))
		wGrace := startRequest(hWrite, cookie, map[string]string{"X-Writer": "grace"})
		waitChan(t, resultChan(entered), "grace writer handler")
		wBob := startRequest(hWrite, cookie, map[string]string{"X-Writer": "bob"})
		waitChan(t, resultChan2(entered), "bob writer handler")
		close(writeGate)
		rrGrace := waitResult(t, wGrace, "grace writer")
		rrBob := waitResult(t, wBob, "bob writer")
		graceCookies := sessionCookiesOf(rrGrace)
		bobCookies := sessionCookiesOf(rrBob)
		c.Check(len(graceCookies) == 1 && len(bobCookies) == 1, "modified requests must each seal one cookie, got %d and %d", len(graceCookies), len(bobCookies))
		if len(graceCookies) == 1 && len(bobCookies) == 1 {
			c.Check(graceCookies[0].Value != bobCookies[0].Value, "modified requests shared one cookie value")
			gs, gok := openState(t, graceCookies[0].Value, key)
			bs, bok := openState(t, bobCookies[0].Value, key)
			c.Check(gok && gs.Data["name"] == "Grace" && gs.Data["data"].([]byte)[0] == 9, "grace cookie wrong: ok=%v data=%v", gok, gs.Data)
			c.Check(bok && bs.Data["name"] == "Bob" && bs.Data["data"].([]byte)[0] == 1, "bob cookie wrong: ok=%v data=%v", bok, bs.Data)
			c.Check(gok && gs.Expiry.Equal(expiry) && bok && bs.Expiry.Equal(expiry), "modified requests changed absolute expiry")
		}
		_, writeSeals := ccWrite.counts()
		c.Check(writeSeals == 2, "two modified requests used %d seals, expected 2 independent seals", writeSeals)
		opensW, _ := ccWrite.counts()
		c.Check(opensW == 1, "two same-cookie writers used %d Opens, expected 1", opensW)

		// Pop and Remove produce independent encodings and never share the
		// read-only bytes of other requests.
		ccPop := newCountingCodec()
		sPop := sessions.New(key[:])
		sPop.Codec = ccPop
		hPop := sPop.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			popped := sPop.PopString(r, "name")
			sPop.Remove(r, "data")
			fmt.Fprint(w, popped)
		}))
		rrPop := performRequest(hPop, cookie, nil)
		c.Check(rrPop.Body.String() == "Ada", "PopString returned %q", rrPop.Body.String())
		popCookies := sessionCookiesOf(rrPop)
		c.Check(len(popCookies) == 1, "Pop/Remove registered %d cookies, expected one", len(popCookies))
		if len(popCookies) == 1 {
			st, ok := openState(t, popCookies[0].Value, key)
			c.Check(ok, "Pop cookie did not decode")
			c.Check(ok && st.Data["name"] == nil && st.Data["data"] == nil && st.Expiry.Equal(expiry), "Pop/Remove cookie wrong: ok=%v data=%v", ok, st.Data)
		}
		_, popSeals := ccPop.counts()
		c.Check(popSeals == 1, "Pop/Remove request used %d seals, expected one independent seal", popSeals)

		// Destroy still sends a delete cookie.
		ccDestroy := newCountingCodec()
		sDestroy := sessions.New(key[:])
		sDestroy.Codec = ccDestroy
		hDestroy := sDestroy.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sDestroy.Destroy(r)
			fmt.Fprint(w, "gone")
		}))
		rrDestroy := performRequest(hDestroy, cookie, nil)
		destroyCookies := sessionCookiesOf(rrDestroy)
		c.Check(len(destroyCookies) == 1, "Destroy sent %d cookies, expected one", len(destroyCookies))
		if len(destroyCookies) == 1 {
			c.Check(destroyCookies[0].Value == "" && destroyCookies[0].MaxAge < 0, "Destroy cookie not expired: %+v", destroyCookies[0])
		}
		_, destroySeals := ccDestroy.counts()
		c.Check(destroySeals == 0, "Destroy sealed %d cookies", destroySeals)
		c.Check(rrDestroy.Body.String() == "gone", "Destroy handler body=%q", rrDestroy.Body.String())

		// Nested Enable reuses one cache and commits once.
		ccNested := newCountingCodec()
		sNested := sessions.New(key[:])
		sNested.Codec = ccNested
		inner := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			sNested.Put(r, "nested", "value")
			fmt.Fprint(w, sNested.GetString(r, "nested"))
		})
		nested := sNested.Enable(sNested.Enable(inner))
		rrNested := performRequest(nested, cookie, nil)
		c.Check(rrNested.Body.String() == "value", "nested handler body=%q", rrNested.Body.String())
		nestedCookies := sessionCookiesOf(rrNested)
		c.Check(len(nestedCookies) == 1, "nested Enable registered %d cookies, expected one", len(nestedCookies))
		opensN, sealsN := ccNested.counts()
		c.Check(opensN == 1, "nested Enable loaded %d times, expected once", opensN)
		c.Check(sealsN == 1, "nested Enable sealed %d times, expected once", sealsN)
		if len(nestedCookies) == 1 {
			st, ok := openState(t, nestedCookies[0].Value, key)
			c.Check(ok && st.Data["nested"] == "value", "nested cookie wrong: ok=%v data=%v", ok, st.Data)
		}

		// Nested read-only old-key rekey commits only once.
		ccNestedRead := newCountingCodec()
		sNestedRead := sessions.New(newKey[:], key[:])
		sNestedRead.Codec = ccNestedRead
		nestedRead := sNestedRead.Enable(sNestedRead.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, sNestedRead.GetString(r, "name"))
		})))
		rrNestedRead := performRequest(nestedRead, cookie, nil)
		nestedReadCookies := sessionCookiesOf(rrNestedRead)
		c.Check(rrNestedRead.Body.String() == "Ada", "nested read body=%q", rrNestedRead.Body.String())
		c.Check(len(nestedReadCookies) == 1, "nested read-only rekey registered %d cookies, expected one", len(nestedReadCookies))
		_, nestedReadSeals := ccNestedRead.counts()
		c.Check(nestedReadSeals == 1, "nested read-only rekey sealed %d times, expected once", nestedReadSeals)

		// A failure while wrapping must not flush the buffered business body.
		ccLong := newCountingCodec()
		sLong := sessions.New(key[:])
		sLong.Codec = ccLong
		sLong.ErrorHandler = func(w http.ResponseWriter, r *http.Request, err error) {
			w.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(w, "WRAP_ERROR")
		}
		longHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, "business-body")
			sLong.Put(r, "huge", bytes.Repeat([]byte{0xaa}, 6000))
		})
		rrLong := performRequest(sLong.Enable(longHandler), "", nil)
		c.Check(rrLong.Code == http.StatusInternalServerError, "long cookie failure should use ErrorHandler, code=%d", rrLong.Code)
		c.Check(rrLong.Body.String() == "WRAP_ERROR", "buffered business body leaked on wrap failure: %q", rrLong.Body.String())
		c.Check(!bytes.Contains(rrLong.Body.Bytes(), []byte("business-body")), "buffered business body leaked into the error response")

		// A sealing error follows the same ErrorHandler path and is not shared.
		ccSealErr := newCountingCodec()
		sSealErr := sessions.New(key[:])
		sSealErr.Codec = ccSealErr
		sSealErr.ErrorHandler = func(w http.ResponseWriter, r *http.Request, err error) {
			w.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(w, "SEAL_ERROR")
		}
		var sealFailOnce sync.Once
		ccSealErr.setSealErr(func(plain []byte, k [32]byte) error {
			failed := false
			sealFailOnce.Do(func() { failed = true })
			if failed {
				return errors.New("synthetic seal failure")
			}
			return nil
		})
		sealErrHandler := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, "business-body")
			sSealErr.Put(r, "name", "Changed")
		})
		rrSealErr := performRequest(sSealErr.Enable(sealErrHandler), cookie, nil)
		c.Check(rrSealErr.Code == http.StatusInternalServerError && rrSealErr.Body.String() == "SEAL_ERROR", "seal error path wrong: code=%d body=%q", rrSealErr.Code, rrSealErr.Body.String())
		ccSealErr.setSealErr(nil)
		rrSealRetry := performRequest(sSealErr.Enable(sealErrHandler), cookie, nil)
		c.Check(rrSealRetry.Code == http.StatusOK, "seal retry failed with code=%d body=%q", rrSealRetry.Code, rrSealRetry.Body.String())
		retryCookies := sessionCookiesOf(rrSealRetry)
		c.Check(len(retryCookies) == 1, "seal retry registered %d cookies", len(retryCookies))
		if len(retryCookies) == 1 {
			st, ok := openState(t, retryCookies[0].Value, key)
			c.Check(ok && st.Data["name"] == "Changed", "seal retry cookie wrong: ok=%v data=%v", ok, st.Data)
		}

		// An authentication error only affects its own request.
		ccIsolate := newCountingCodec()
		sIsolate := sessions.New(key[:])
		sIsolate.Codec = ccIsolate
		sIsolate.ErrorHandler = func(w http.ResponseWriter, r *http.Request, err error) {
			w.WriteHeader(http.StatusInternalServerError)
			fmt.Fprint(w, "ISO_AUTH_ERROR")
		}
		ccIsolate.setOpenErr(func(token string) error {
			if token == cookie {
				return errors.New("synthetic only-cookie failure")
			}
			return nil
		})
		otherCookie := sealState(t, sessionState{Data: map[string]interface{}{"name": "Bob"}, Expiry: expiry}, key)
		hIsolate := sIsolate.Enable(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			fmt.Fprint(w, sIsolate.GetString(r, "name"))
		}))
		bad := performRequest(hIsolate, cookie, nil)
		good := performRequest(hIsolate, otherCookie, nil)
		c.Check(bad.Code == http.StatusInternalServerError && bad.Body.String() == "ISO_AUTH_ERROR", "failing request got code=%d body=%q", bad.Code, bad.Body.String())
		c.Check(good.Code == http.StatusOK && good.Body.String() == "Bob", "other cookie affected by failure: code=%d body=%q", good.Code, good.Body.String())
	})
}

func waitForClosed(t *testing.T, ch <-chan struct{}, what string) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(5 * time.Second):
		t.Fatalf("timeout waiting for %s", what)
	}
}
