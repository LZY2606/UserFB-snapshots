// Copyright 2026 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"fmt"
	"net/http"
	"net/http/cookiejar"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"

	"github.com/gorilla/securecookie"
)

const shardTestName = "workspace-session"

var (
	shardTestKeyNew = []byte("new-auth-key-0123456789abcdef0123456789")
	shardTestKeyOld = []byte("old-auth-key-0123456789abcdef0123456789")
)

// newShardTestStore returns a CookieStore with sharding enabled and a small
// budget so tests exercise many fragments with modest payloads. The default
// Secure/SameSite defaults are relaxed for the plain-HTTP jar harness.
func newShardTestStore(t *testing.T, budget int, keys ...[]byte) *CookieStore {
	t.Helper()
	if len(keys) == 0 {
		keys = [][]byte{[]byte("shard-test-auth-key-0123456789abcdef")}
	}
	store := NewCookieStore(keys...).EnableSharding(budget)
	store.Options.Secure = false
	store.Options.SameSite = http.SameSiteLaxMode
	return store
}

// shardJarHarness drives a CookieStore through httptest.ResponseRecorder and a
// real net/http/cookiejar. It never binds a TCP port, which keeps the tests
// runnable in sandboxes that forbid listen(), while still exercising the full
// browser cookie lifecycle: Set-Cookie parsing, jar storage, expiry and
// Cookie-header replay.
type shardJarHarness struct {
	t     *testing.T
	store *CookieStore
	jar   http.CookieJar
	base  string
	u     *url.URL
}

func newShardJarHarness(t *testing.T, store *CookieStore) *shardJarHarness {
	t.Helper()
	jar, err := cookiejar.New(nil)
	if err != nil {
		t.Fatalf("cookiejar.New: %v", err)
	}
	const base = "http://workspace.example"
	u, err := url.Parse(base + "/")
	if err != nil {
		t.Fatalf("url.Parse: %v", err)
	}
	return &shardJarHarness{t: t, store: store, jar: jar, base: base, u: u}
}

// request builds a request for path carrying every cookie the jar currently
// holds for the harness host.
func (h *shardJarHarness) request(path string) *http.Request {
	req := httptest.NewRequest(http.MethodGet, h.base+path, nil)
	for _, c := range h.jar.Cookies(h.u) {
		// Replay only name/value, as a browser does in the Cookie header.
		req.AddCookie(&http.Cookie{Name: c.Name, Value: c.Value})
	}
	return req
}

// roundTrip invokes handler with a fresh recorder and persists the response
// cookies into the jar, mirroring a browser receiving the response.
func (h *shardJarHarness) roundTrip(path string, handler http.HandlerFunc) *httptest.ResponseRecorder {
	h.t.Helper()
	req := h.request(path)
	rec := httptest.NewRecorder()
	handler(rec, req)
	if cookies := rec.Result().Cookies(); len(cookies) > 0 {
		h.jar.SetCookies(h.u, cookies)
	}
	return rec
}

func (h *shardJarHarness) jarCookieNames() []string {
	cookies := h.jar.Cookies(h.u)
	names := make([]string, 0, len(cookies))
	for _, c := range cookies {
		names = append(names, c.Name)
	}
	return names
}

func shardCookieNames(cookies []*http.Cookie, sessionName string) []string {
	var names []string
	prefix := sessionName + shardNameMarker
	for _, c := range cookies {
		if strings.HasPrefix(c.Name, prefix) {
			names = append(names, c.Name)
		}
	}
	return names
}

// shardGroupCookies saves values with store and returns the fragment cookies
// as request-ready name/value pairs. The setup requires at least two
// fragments so rejection cases are meaningful.
func shardGroupCookies(t *testing.T, store *CookieStore, values map[interface{}]interface{}) []*http.Cookie {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	rec := httptest.NewRecorder()
	session := NewSession(store, shardTestName)
	session.Values = values
	if err := store.Save(req, rec, session); err != nil {
		t.Fatalf("setup save failed: %v", err)
	}
	var fragments []*http.Cookie
	for _, c := range rec.Result().Cookies() {
		_, _, _, ok, malformed := parseShardFragmentName(c.Name, shardTestName)
		if malformed {
			t.Fatalf("setup produced malformed fragment name %q", c.Name)
		}
		if ok {
			fragments = append(fragments, &http.Cookie{Name: c.Name, Value: c.Value})
		}
	}
	if len(fragments) < 2 {
		t.Fatalf("test setup expected a multi-shard group, got %d fragment(s)", len(fragments))
	}
	return fragments
}

func decodeRequestCookies(t *testing.T, store *CookieStore, cookies ...*http.Cookie) (*Session, error) {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	for _, c := range cookies {
		req.AddCookie(c)
	}
	return store.New(req, shardTestName)
}

func bigShardValues(size int, marker string) map[interface{}]interface{} {
	return map[interface{}]interface{}{
		"marker": marker,
		"blob":   strings.Repeat("L", size),
	}
}

// ---------------------------------------------------------------------------
// Configuration / wire format
// ---------------------------------------------------------------------------

func TestShardingIsExplicitAndDefaultUnchanged(t *testing.T) {
	store := NewCookieStore([]byte("default-store-key-0123456789abcdef"))
	if store.Sharding != nil {
		t.Fatal("sharding must be disabled (nil Sharding) by default")
	}

	// A session larger than securecookie's default 4096 encoded cap cannot be
	// saved by the unmodified single-cookie store.
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	rec := NewRecorder()
	session, err := store.New(req, shardTestName)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	session.Values["big"] = strings.Repeat("x", 20000)
	if err := session.Save(req, rec); err == nil {
		t.Fatal("expected an error saving an oversized session without sharding")
	}

	// A small session still produces exactly one canonical cookie.
	small := NewSession(store, shardTestName)
	small.Values["foo"] = "bar"
	rec2 := NewRecorder()
	if err := store.Save(req, rec2, small); err != nil {
		t.Fatalf("small save: %v", err)
	}
	setCookies := rec2.Result().Cookies()
	if len(setCookies) != 1 || setCookies[0].Name != shardTestName {
		t.Fatalf("expected exactly one canonical cookie, got %#v", setCookies)
	}
}

func TestShardSplitFormatAndBudget(t *testing.T) {
	const budget = 256
	store := NewCookieStore([]byte("format-test-key-0123456789abcdef01")).EnableSharding(budget)
	if got := store.Sharding.MaxCookieBytes; got != budget {
		t.Fatalf("budget not stored: got %d want %d", got, budget)
	}

	values := bigShardValues(5000, "format")
	encoded, err := securecookie.EncodeMulti(shardTestName, values, store.Codecs...)
	if err != nil {
		t.Fatalf("encode: %v", err)
	}

	chunks := splitEncodedSession(encoded, budget)
	if want := store.Sharding.ShardCount(len(encoded)); len(chunks) != want {
		t.Fatalf("chunk count: got %d want %d (encoded len %d)", len(chunks), want, len(encoded))
	}
	var rebuilt strings.Builder
	for i, chunk := range chunks {
		if len(chunk) > budget {
			t.Fatalf("chunk %d is %d bytes, exceeds budget %d", i, len(chunk), budget)
		}
		rebuilt.WriteString(chunk)
	}
	if rebuilt.String() != encoded {
		t.Fatal("chunk concatenation does not reproduce the encoded session")
	}

	// Save through the store and inspect the emitted fragment cookies.
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	rec := NewRecorder()
	session := NewSession(store, shardTestName)
	session.Values = values
	if err := store.Save(req, rec, session); err != nil {
		t.Fatalf("Save: %v", err)
	}

	var fragments []*http.Cookie
	generations := map[string]int{}
	totals := map[int]bool{}
	indices := map[int]bool{}
	for _, c := range rec.Result().Cookies() {
		gen, index, total, ok, malformed := parseShardFragmentName(c.Name, shardTestName)
		if malformed {
			t.Fatalf("malformed fragment name %q", c.Name)
		}
		if !ok {
			t.Fatalf("unexpected non-fragment cookie %q", c.Name)
		}
		if len(c.Value) > budget {
			t.Fatalf("fragment %s value length %d exceeds budget %d", c.Name, len(c.Value), budget)
		}
		generations[gen]++
		totals[total] = true
		indices[index] = true
		fragments = append(fragments, c)
	}
	if len(generations) != 1 {
		t.Fatalf("fragments do not share one generation: %v", generations)
	}
	if len(totals) != 1 {
		t.Fatalf("fragments disagree on total: %v", totals)
	}
	var total int
	for n := range totals {
		total = n
	}
	if len(fragments) != total {
		t.Fatalf("emitted %d fragments but total declares %d", len(fragments), total)
	}
	for i := 0; i < total; i++ {
		if !indices[i] {
			t.Fatalf("fragment index %d missing from emitted group", i)
		}
	}

	// The emitted group must decode back to the original values.
	decoded, err := decodeRequestCookies(t, store, shardTestRequestCookies(fragments)...)
	if err != nil {
		t.Fatalf("decoding emitted group: %v", err)
	}
	if decoded.IsNew {
		t.Fatal("decoded session should not be new")
	}
	if got := decoded.Values["marker"]; got != "format" {
		t.Fatalf("marker: got %v", got)
	}
	if got, _ := decoded.Values["blob"].(string); got != strings.Repeat("L", 5000) {
		t.Fatalf("blob length: got %d", len(got))
	}

	t.Logf("encoded session=%d bytes, budget=%d, shards=%d, fragment name max=%d",
		len(encoded), budget, total, maxFragmentNameLen(shardTestName, total))
}

func shardTestRequestCookies(cookies []*http.Cookie) []*http.Cookie {
	out := make([]*http.Cookie, 0, len(cookies))
	for _, c := range cookies {
		out = append(out, &http.Cookie{Name: c.Name, Value: c.Value})
	}
	return out
}

// maxFragmentNameLen mirrors shardFragmentName worst-case digit widths for
// capacity documentation assertions.
func maxFragmentNameLen(sessionName string, total int) int {
	last := shardFragmentName(sessionName, strings.Repeat("a", shardGenBytes*2), total-1, total)
	return len(last)
}

// ---------------------------------------------------------------------------
// End-to-end cookie-jar flows with httptest recorder + cookiejar
// ---------------------------------------------------------------------------

// TestShardJarLargeToSmall drives the required large -> small transition with
// a real cookie jar: a big sharded save, a read, a shrinking save that writes
// the canonical cookie and expires every previous-generation fragment, then a
// final read that must succeed from the single cookie.
func TestShardJarLargeToSmall(t *testing.T) {
	// Budget is large enough that the shrunk session's encoded form fits one
	// cookie (unlike the 6000-byte payload which needs many fragments).
	const budget = 1024
	store := newShardTestStore(t, budget)
	h := newShardJarHarness(t, store)

	var handlerErr error
	handle := func(w http.ResponseWriter, r *http.Request, mutate func(*Session)) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			handlerErr = fmt.Errorf("Get: %w", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		if mutate != nil {
			mutate(session)
		}
		if err := session.Save(r, w); err != nil {
			handlerErr = fmt.Errorf("Save: %w", err)
			w.WriteHeader(http.StatusInternalServerError)
			return
		}
		w.WriteHeader(http.StatusOK)
	}

	// Round 1: large session -> many fragments in the jar.
	rec1 := h.roundTrip("/large", func(w http.ResponseWriter, r *http.Request) {
		handle(w, r, func(s *Session) {
			s.Values["marker"] = "large"
			s.Values["blob"] = strings.Repeat("L", 6000)
		})
	})
	if handlerErr != nil {
		t.Fatal(handlerErr)
	}
	firstCookies := rec1.Result().Cookies()
	firstShards := shardCookieNames(firstCookies, shardTestName)
	if len(firstShards) < 3 {
		t.Fatalf("expected several shards for 6000 bytes at budget 200, got %d", len(firstShards))
	}
	for _, c := range firstCookies {
		if _, _, _, ok, _ := parseShardFragmentName(c.Name, shardTestName); ok && len(c.Value) > budget {
			t.Fatalf("fragment %s exceeds budget", c.Name)
		}
	}
	if names := h.jarCookieNames(); len(names) != len(firstShards) {
		t.Fatalf("jar holds %d cookies after large save, want %d shards: %v", len(names), len(firstShards), names)
	}
	t.Logf("large save produced %d shards", len(firstShards))

	// Round 2: read-only inspection through the jar.
	var readSession *Session
	rec2 := h.roundTrip("/read", func(w http.ResponseWriter, r *http.Request) {
		readSession, handlerErr = store.Get(r, shardTestName)
		if handlerErr != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, readSession.Values["blob"].(string))
	})
	if handlerErr != nil {
		t.Fatalf("read from shards: %v", handlerErr)
	}
	if rec2.Code != http.StatusOK || rec2.Body.String() != strings.Repeat("L", 6000) {
		t.Fatalf("shard read mismatch: code=%d bodyLen=%d", rec2.Code, rec2.Body.Len())
	}
	if readSession.IsNew {
		t.Fatal("session read from shards must be existing")
	}

	// Round 3: shrink to a tiny value -> canonical single cookie; old
	// fragments must be expired.
	rec3 := h.roundTrip("/small", func(w http.ResponseWriter, r *http.Request) {
		handle(w, r, func(s *Session) {
			s.Values["marker"] = "small"
			s.Values["blob"] = "shrunk"
		})
	})
	if handlerErr != nil {
		t.Fatal(handlerErr)
	}
	var sawCanonical bool
	expiredOld := 0
	for _, c := range rec3.Result().Cookies() {
		if c.Name == shardTestName {
			sawCanonical = true
			if c.Value == "" || c.MaxAge < 0 {
				t.Fatalf("canonical replacement cookie must carry the small value, got %#v", c)
			}
			continue
		}
		if strings.HasPrefix(c.Name, shardTestName+shardNameMarker) {
			if c.MaxAge != -1 {
				t.Fatalf("old fragment %s was not expired (MaxAge=%d)", c.Name, c.MaxAge)
			}
			expiredOld++
		}
	}
	if !sawCanonical {
		t.Fatal("shrunk save did not write the canonical single cookie")
	}
	if expiredOld != len(firstShards) {
		t.Fatalf("expired %d old fragments, want %d", expiredOld, len(firstShards))
	}
	for _, name := range h.jarCookieNames() {
		if strings.HasPrefix(name, shardTestName+shardNameMarker) {
			t.Fatalf("old fragment %s survived in the jar after shrink", name)
		}
	}
	if names := h.jarCookieNames(); len(names) != 1 || names[0] != shardTestName {
		t.Fatalf("jar should contain only the canonical cookie, got %v", names)
	}

	// Round 4: read through the jar using the legacy single-cookie path.
	var smallSession *Session
	rec4 := h.roundTrip("/read-small", func(w http.ResponseWriter, r *http.Request) {
		smallSession, handlerErr = store.Get(r, shardTestName)
		if handlerErr != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, smallSession.Values["marker"].(string))
	})
	if handlerErr != nil {
		t.Fatalf("read from shrunk single cookie: %v", handlerErr)
	}
	if rec4.Body.String() != "small" || smallSession.IsNew {
		t.Fatalf("shrunk session mismatch: body=%q isNew=%v", rec4.Body.String(), smallSession.IsNew)
	}
}

// TestShardJarLogout verifies that deleting a session expires the canonical
// cookie and every fragment of the current generation through the jar, after
// which the next request starts a fresh session.
func TestShardJarLogout(t *testing.T) {
	store := newShardTestStore(t, 200)
	h := newShardJarHarness(t, store)
	var preLogoutShardCount int

	h.roundTrip("/large", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Errorf("Get: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		session.Values["blob"] = strings.Repeat("D", 4000)
		if err := session.Save(r, w); err != nil {
			t.Errorf("Save: %v", err)
		}
	})
	if preShards := shardCookieNames(h.jar.Cookies(h.u), shardTestName); len(preShards) < 2 {
		t.Fatalf("setup: expected shards in jar, got %v", h.jarCookieNames())
	} else {
		// Keep the count for the logout response assertion below.
		preLogoutShardCount = len(preShards)
	}

	rec := h.roundTrip("/logout", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Errorf("Get before logout: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		session.Options.MaxAge = -1
		if err := session.Save(r, w); err != nil {
			t.Errorf("logout Save: %v", err)
			w.WriteHeader(http.StatusInternalServerError)
			return
		}
	})

	cookies := rec.Result().Cookies()
	// Deletion emits one expiry cookie for the canonical name plus one for
	// every fragment name carried by the request.
	if want := 1 + preLogoutShardCount; len(cookies) != want {
		t.Fatalf("logout should expire canonical + %d fragments (%d cookies), got %d",
			preLogoutShardCount, want, len(cookies))
	}
	names := map[string]bool{}
	for _, c := range cookies {
		names[c.Name] = true
		if c.MaxAge != -1 {
			t.Fatalf("logout cookie %s has MaxAge=%d, want -1", c.Name, c.MaxAge)
		}
	}
	if !names[shardTestName] {
		t.Fatal("logout response did not expire the canonical cookie")
	}

	if remaining := h.jar.Cookies(h.u); len(remaining) != 0 {
		t.Fatalf("jar still holds %d cookies after logout: %v", len(remaining), shardTestCookieNames(remaining))
	}

	// Next request has no session cookies -> brand new session, no error.
	var after *Session
	h.roundTrip("/after", func(w http.ResponseWriter, r *http.Request) {
		var err error
		after, err = store.Get(r, shardTestName)
		if err != nil {
			t.Errorf("Get after logout: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, "fresh")
	})
	if after == nil || !after.IsNew {
		t.Fatalf("expected a new session after logout, got %#v", after)
	}
}

func shardTestCookieNames(cs []*http.Cookie) []string {
	out := make([]string, 0, len(cs))
	for _, c := range cs {
		out = append(out, c.Name)
	}
	return out
}

// TestShardShrinkFewerFragments checks the shard -> fewer-shards transition:
// the old (larger) generation's fragment names all receive expiry cookies and
// the jar converges to exactly the new generation's group.
func TestShardShrinkFewerFragments(t *testing.T) {
	store := newShardTestStore(t, 500)
	h := newShardJarHarness(t, store)

	rec1 := h.roundTrip("/big", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Fatal(err)
		}
		session.Values["blob"] = strings.Repeat("B", 12000)
		if err := session.Save(r, w); err != nil {
			t.Fatal(err)
		}
	})
	oldFrags := rec1.Result().Cookies()
	oldNames := shardCookieNames(oldFrags, shardTestName)
	if len(oldNames) < 5 {
		t.Fatalf("expected >=5 old shards, got %d", len(oldNames))
	}
	oldGen := mustGeneration(t, oldNames[0], shardTestName)

	rec2 := h.roundTrip("/medium", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Fatal(err)
		}
		session.Values["blob"] = strings.Repeat("M", 1800)
		if err := session.Save(r, w); err != nil {
			t.Fatal(err)
		}
	})
	var newGen string
	newCount := 0
	expired := map[string]bool{}
	for _, c := range rec2.Result().Cookies() {
		if gen, _, total, ok, malformed := parseShardFragmentName(c.Name, shardTestName); ok {
			if malformed {
				t.Fatalf("malformed name %q", c.Name)
			}
			if c.MaxAge == -1 {
				expired[c.Name] = true
				continue
			}
			newCount++
			if newGen == "" {
				newGen = gen
			} else if newGen != gen {
				t.Fatal("new group fragments share no generation")
			}
			if total < 2 {
				t.Fatalf("medium payload should still shard at budget 500, total=%d", total)
			}
		}
	}
	if newGen == "" || newGen == oldGen {
		t.Fatalf("expected a fresh generation after re-save; old=%q new=%q", oldGen, newGen)
	}
	for _, name := range oldNames {
		if !expired[name] {
			t.Fatalf("old fragment %s was not expired by the shrinking save", name)
		}
	}
	jarNames := h.jarCookieNames()
	for _, name := range jarNames {
		if gen, _, _, ok, _ := parseShardFragmentName(name, shardTestName); ok && gen == oldGen {
			t.Fatalf("old generation fragment %s remains in jar", name)
		}
	}
	if len(jarNames) != newCount {
		t.Fatalf("jar has %d cookies, new group has %d: %v", len(jarNames), newCount, jarNames)
	}

	// The new group reads back correctly through the jar.
	var got string
	h.roundTrip("/read", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Errorf("read new group: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		got, _ = session.Values["blob"].(string)
	})
	if got != strings.Repeat("M", 1800) {
		t.Fatalf("new group content mismatch: len=%d", len(got))
	}
}

func mustGeneration(t *testing.T, name, sessionName string) string {
	t.Helper()
	gen, _, _, ok, malformed := parseShardFragmentName(name, sessionName)
	if !ok || malformed {
		t.Fatalf("cannot parse generation from %q", name)
	}
	return gen
}

// TestShardJarMixedGenerations seeds the cookie jar with fragments from two
// saves (the state a browser could be in if it missed an expiry response) and
// drives a request through the recorder/jar harness: the whole group must be
// rejected rather than assembling whatever pieces are present.
func TestShardJarMixedGenerations(t *testing.T) {
	store := newShardTestStore(t, 128)
	h := newShardJarHarness(t, store)

	groupA := shardGroupCookies(t, store, bigShardValues(3000, "A"))
	groupB := shardGroupCookies(t, store, bigShardValues(3000, "B"))

	mixed := append(append([]*http.Cookie{}, groupA...), groupB[0])
	jarCookies := make([]*http.Cookie, 0, len(mixed))
	for _, c := range mixed {
		jarCookies = append(jarCookies, &http.Cookie{Name: c.Name, Value: c.Value, Path: "/"})
	}
	h.jar.SetCookies(h.u, jarCookies)

	var getErr error
	rec := h.roundTrip("/mixed", func(w http.ResponseWriter, r *http.Request) {
		_, getErr = store.Get(r, shardTestName)
		if getErr != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		w.WriteHeader(http.StatusOK)
	})
	if getErr == nil || !strings.Contains(getErr.Error(), "mix generation") {
		t.Fatalf("jar mixed-generation request must be rejected, got err=%v status=%d", getErr, rec.Code)
	}
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("expected HTTP 400 for rejected group, got %d", rec.Code)
	}
}

// TestShardJarLegacyAndShardsCoexist puts both the pre-sharding single cookie
// and a complete new shard group into the jar and verifies the explicit
// shards-first selection order through the real jar replay path.
func TestShardJarLegacyAndShardsCoexist(t *testing.T) {
	store := newShardTestStore(t, 128)
	h := newShardJarHarness(t, store)

	legacyValue, err := securecookie.EncodeMulti(shardTestName,
		map[interface{}]interface{}{"marker": "legacy-jar"}, store.Codecs...)
	if err != nil {
		t.Fatal(err)
	}
	shards := shardGroupCookies(t, store, bigShardValues(3000, "sharded-jar"))

	jarCookies := []*http.Cookie{{Name: shardTestName, Value: legacyValue, Path: "/"}}
	for _, c := range shards {
		jarCookies = append(jarCookies, &http.Cookie{Name: c.Name, Value: c.Value, Path: "/"})
	}
	h.jar.SetCookies(h.u, jarCookies)

	var session *Session
	var getErr error
	h.roundTrip("/coexist", func(w http.ResponseWriter, r *http.Request) {
		session, getErr = store.Get(r, shardTestName)
		if getErr != nil {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, session.Values["marker"].(string))
	})
	if getErr != nil {
		t.Fatalf("valid shard group alongside legacy cookie must decode: %v", getErr)
	}
	if session.Values["marker"] != "sharded-jar" {
		t.Fatalf("shards must take precedence over the legacy cookie, marker=%v", session.Values["marker"])
	}
}

// ---------------------------------------------------------------------------
// Rejection cases: missing / duplicate / mixed generations / bad fragments
// ---------------------------------------------------------------------------

func TestShardGroupRejection(t *testing.T) {
	store := newShardTestStore(t, 128)
	groupA := shardGroupCookies(t, store, bigShardValues(3000, "A"))
	groupB := shardGroupCookies(t, store, bigShardValues(3000, "B"))
	if len(groupA) < 3 || len(groupB) < 3 {
		t.Fatalf("setup groups too small: A=%d B=%d", len(groupA), len(groupB))
	}

	// Sanity: the intact group decodes.
	if sess, err := decodeRequestCookies(t, store, groupA...); err != nil {
		t.Fatalf("intact group should decode: %v", err)
	} else if sess.Values["marker"] != "A" {
		t.Fatalf("marker = %v", sess.Values["marker"])
	}

	tests := []struct {
		name    string
		cookies []*http.Cookie
		wantSub string
	}{
		{
			name:    "missing last fragment",
			cookies: groupA[:len(groupA)-1],
			wantSub: "incomplete",
		},
		{
			name:    "missing middle fragment",
			cookies: append(append([]*http.Cookie{}, groupA[:1]...), groupA[2:]...),
			wantSub: "incomplete",
		},
		{
			name:    "duplicate fragment",
			cookies: append(append([]*http.Cookie{}, groupA...), groupA[0]),
			wantSub: "duplicate",
		},
		{
			name:    "mixed generations A+B full groups",
			cookies: append(append([]*http.Cookie{}, groupA...), groupB...),
			wantSub: "mix generation",
		},
		{
			name:    "mixed generations one foreign fragment",
			cookies: append(append([]*http.Cookie{}, groupA...), groupB[0]),
			wantSub: "mix generation",
		},
		{
			name: "malformed shard name",
			cookies: append(append([]*http.Cookie{}, groupA...),
				&http.Cookie{Name: shardTestName + shardNameMarker + "not-a-valid-fragment", Value: "x"}),
			wantSub: "malformed",
		},
		{
			name: "inconsistent total metadata",
			cookies: withRenamed(groupA, 0, func(name string) string {
				gen := mustGeneration(t, groupA[0].Name, shardTestName)
				return shardFragmentName(shardTestName, gen, 0, 99)
			}),
			wantSub: "inconsistent shard total",
		},
		{
			name:    "tampered chunk fails signature",
			cookies: tamperFirstChunk(groupA),
			wantSub: "securecookie",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			sess, err := decodeRequestCookies(t, store, tc.cookies...)
			if err == nil {
				t.Fatalf("expected rejection, session values=%v isNew=%v", sess.Values, sess.IsNew)
			}
			if !strings.Contains(err.Error(), tc.wantSub) {
				t.Fatalf("error %q does not contain %q", err.Error(), tc.wantSub)
			}
			if sess != nil && len(sess.Values) != 0 {
				t.Fatalf("rejected session must not expose decoded values, got %v", sess.Values)
			}
		})
	}
}

// withRenamed returns a copy of cookies with the cookie at index idx renamed
// via rename (value unchanged).
func withRenamed(cookies []*http.Cookie, idx int, rename func(string) string) []*http.Cookie {
	out := make([]*http.Cookie, len(cookies))
	copy(out, cookies)
	out[idx] = &http.Cookie{Name: rename(cookies[idx].Name), Value: cookies[idx].Value}
	return out
}

// tamperFirstChunk flips the first byte of the first fragment value to a
// different base64url character; the reassembled session must fail MAC
// verification (or base64/timestamp parsing) rather than decode.
func tamperFirstChunk(cookies []*http.Cookie) []*http.Cookie {
	out := make([]*http.Cookie, len(cookies))
	copy(out, cookies)
	c := *out[0]
	v := []byte(c.Value)
	if len(v) > 0 {
		if v[0] == 'A' {
			v[0] = 'B'
		} else {
			v[0] = 'A'
		}
	}
	c.Value = string(v)
	out[0] = &c
	return out
}

// ---------------------------------------------------------------------------
// Legacy compatibility and explicit selection order
// ---------------------------------------------------------------------------

func TestShardLegacyCookieStillRead(t *testing.T) {
	store := newShardTestStore(t, 128)
	legacyValue, err := securecookie.EncodeMulti(shardTestName,
		map[interface{}]interface{}{"marker": "legacy"}, store.Codecs...)
	if err != nil {
		t.Fatal(err)
	}
	sess, err := decodeRequestCookies(t, store, &http.Cookie{Name: shardTestName, Value: legacyValue})
	if err != nil {
		t.Fatalf("legacy single cookie must still decode: %v", err)
	}
	if sess.IsNew {
		t.Fatal("legacy cookie should mark session existing")
	}
	if sess.Values["marker"] != "legacy" {
		t.Fatalf("marker = %v", sess.Values["marker"])
	}
}

func TestShardSelectionOrderShardsFirstAndNoDowngrade(t *testing.T) {
	store := newShardTestStore(t, 128)

	legacyValue, err := securecookie.EncodeMulti(shardTestName,
		map[interface{}]interface{}{"marker": "legacy-data"}, store.Codecs...)
	if err != nil {
		t.Fatal(err)
	}
	legacyCookie := &http.Cookie{Name: shardTestName, Value: legacyValue}
	shards := shardGroupCookies(t, store, bigShardValues(3000, "sharded-data"))

	// Both representations present: the complete, valid shard group wins.
	sess, err := decodeRequestCookies(t, store, append([]*http.Cookie{legacyCookie}, shards...)...)
	if err != nil {
		t.Fatalf("valid shards alongside legacy should decode: %v", err)
	}
	if sess.Values["marker"] != "sharded-data" {
		t.Fatalf("expected shard generation data to win, got marker=%v", sess.Values["marker"])
	}

	// Shards present but incomplete + valid legacy: must reject, never fall
	// back to the legacy cookie.
	_, err = decodeRequestCookies(t, store, append([]*http.Cookie{legacyCookie}, shards[:len(shards)-1]...)...)
	if err == nil || !strings.Contains(err.Error(), "incomplete") {
		t.Fatalf("expected whole-group rejection without legacy fallback, got err=%v", err)
	}

	// Shards present but tampered + valid legacy: signature failure wins.
	_, err = decodeRequestCookies(t, store, append([]*http.Cookie{legacyCookie}, tamperFirstChunk(shards)...)...)
	if err == nil {
		t.Fatal("expected tampered shard group to error even with valid legacy cookie")
	}
}

// ---------------------------------------------------------------------------
// Key rotation
// ---------------------------------------------------------------------------

func TestShardKeyRotation(t *testing.T) {
	// Store that issued the old cookies: only the old key.
	oldStore := newShardTestStore(t, 128, shardTestKeyOld)
	oldShards := shardGroupCookies(t, oldStore, bigShardValues(3000, "old-key"))
	oldLegacy, err := securecookie.EncodeMulti(shardTestName,
		map[interface{}]interface{}{"marker": "old-legacy"}, oldStore.Codecs...)
	if err != nil {
		t.Fatal(err)
	}

	// Rotated store: newest key first, old key second (hash-only pairs).
	rotated := NewCookieStore(shardTestKeyNew, nil, shardTestKeyOld, nil).EnableSharding(128)
	rotated.Options.Secure = false
	rotated.Options.SameSite = http.SameSiteLaxMode

	if sess, err := decodeRequestCookies(t, rotated, oldShards...); err != nil {
		t.Fatalf("old-key shards must decode under rotated store: %v", err)
	} else if sess.Values["marker"] != "old-key" {
		t.Fatalf("old shard marker=%v", sess.Values["marker"])
	}
	if sess, err := decodeRequestCookies(t, rotated, &http.Cookie{Name: shardTestName, Value: oldLegacy}); err != nil {
		t.Fatalf("old-key legacy cookie must decode under rotated store: %v", err)
	} else if sess.Values["marker"] != "old-legacy" {
		t.Fatalf("old legacy marker=%v", sess.Values["marker"])
	}

	// New saves use the first (new) key and round-trip on the rotated store.
	newShards := shardGroupCookies(t, rotated, bigShardValues(3000, "new-key"))
	if sess, err := decodeRequestCookies(t, rotated, newShards...); err != nil {
		t.Fatalf("new-key shards should decode: %v", err)
	} else if sess.Values["marker"] != "new-key" {
		t.Fatalf("new shard marker=%v", sess.Values["marker"])
	}

	// An old-only store must not accept new-key fragments: rotation does not
	// weaken verification.
	oldOnly := NewCookieStore(shardTestKeyOld).EnableSharding(128)
	if _, err := decodeRequestCookies(t, oldOnly, newShards...); err == nil {
		t.Fatal("new-key shards must not verify under the old key")
	}

	// A store with an unrelated key rejects old fragments.
	unknown := NewCookieStore([]byte("totally-different-key-0123456789abcde")).EnableSharding(128)
	if _, err := decodeRequestCookies(t, unknown, oldShards...); err == nil {
		t.Fatal("shards signed by an unknown key must be rejected")
	}
}

// ---------------------------------------------------------------------------
// Attribute consistency and deletion scope
// ---------------------------------------------------------------------------

func TestShardAttributesConsistent(t *testing.T) {
	store := NewCookieStore([]byte("attr-key-0123456789abcdef0123456789")).EnableSharding(128)
	store.Options.Path = "/app"
	store.Options.Domain = "example.com"
	store.Options.SameSite = http.SameSiteStrictMode
	store.Options.Secure = true
	store.Options.HttpOnly = true

	req := httptest.NewRequest(http.MethodGet, "https://example.com/app/", nil)
	rec := NewRecorder()
	session, err := store.New(req, shardTestName)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	session.Values = bigShardValues(3000, "attrs")
	if err := session.Save(req, rec); err != nil {
		t.Fatalf("Save: %v", err)
	}

	var fragments []*http.Cookie
	for _, c := range rec.Result().Cookies() {
		if _, _, _, ok, _ := parseShardFragmentName(c.Name, shardTestName); !ok {
			continue
		}
		fragments = append(fragments, c)
		if c.Path != "/app" || c.Domain != "example.com" || c.SameSite != http.SameSiteStrictMode ||
			!c.Secure || !c.HttpOnly {
			t.Fatalf("fragment %s attributes inconsistent: %+v", c.Name, c)
		}
	}
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}

	// Deletion response must carry the same scope attributes on every expiry
	// cookie (canonical + all fragments).
	delReq := httptest.NewRequest(http.MethodGet, "https://example.com/app/", nil)
	for _, c := range fragments {
		delReq.AddCookie(&http.Cookie{Name: c.Name, Value: c.Value})
	}
	loaded, err := store.New(delReq, shardTestName)
	if err != nil {
		t.Fatalf("load for delete: %v", err)
	}
	loaded.Options.MaxAge = -1
	delRec := NewRecorder()
	if err := store.Save(delReq, delRec, loaded); err != nil {
		t.Fatalf("delete Save: %v", err)
	}
	expiryCookies := delRec.Result().Cookies()
	if len(expiryCookies) != len(fragments)+1 {
		t.Fatalf("delete should emit %d expiry cookies (canonical+%d frags), got %d",
			len(fragments)+1, len(fragments), len(expiryCookies))
	}
	for _, c := range expiryCookies {
		if c.MaxAge != -1 {
			t.Fatalf("delete cookie %s MaxAge=%d", c.Name, c.MaxAge)
		}
		if c.Path != "/app" || c.Domain != "example.com" || c.SameSite != http.SameSiteStrictMode ||
			!c.Secure || !c.HttpOnly {
			t.Fatalf("expiry cookie %s attributes inconsistent: %+v", c.Name, c)
		}
	}
}

// ---------------------------------------------------------------------------
// Registry / package-level Save path remains unchanged
// ---------------------------------------------------------------------------

func TestShardRegistrySave(t *testing.T) {
	store := newShardTestStore(t, 160)
	h := newShardJarHarness(t, store)

	rec := h.roundTrip("/registry", func(w http.ResponseWriter, r *http.Request) {
		registry := GetRegistry(r)
		session, err := registry.Get(store, shardTestName)
		if err != nil {
			t.Errorf("Registry.Get: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		session.Values["blob"] = strings.Repeat("R", 5000)
		// Package-level Save uses the same registry and Store interface.
		if err := Save(r, w); err != nil {
			t.Errorf("sessions.Save: %v", err)
			w.WriteHeader(http.StatusInternalServerError)
		}
	})
	if rec.Code != http.StatusOK {
		t.Fatalf("registry round status=%d", rec.Code)
	}
	if shards := shardCookieNames(rec.Result().Cookies(), shardTestName); len(shards) < 2 {
		t.Fatalf("registry save did not emit shards: %v", rec.Header().Values("Set-Cookie"))
	}

	var content string
	h.roundTrip("/read", func(w http.ResponseWriter, r *http.Request) {
		session, err := store.Get(r, shardTestName)
		if err != nil {
			t.Errorf("read: %v", err)
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		content, _ = session.Values["blob"].(string)
	})
	if content != strings.Repeat("R", 5000) {
		t.Fatalf("registry-saved shard content mismatch len=%d", len(content))
	}
}

// ---------------------------------------------------------------------------
// Capacity math (kept in sync with the README capacity section)
// ---------------------------------------------------------------------------

func TestShardCapacityMath(t *testing.T) {
	tests := []struct {
		encodedLen int
		budget     int
		want       int
	}{
		{0, 4000, 0},
		{1, 4000, 1},
		{4000, 4000, 1},
		{4001, 4000, 2},
		{8000, 4000, 2},
		{8001, 4000, 3},
		{20000, 4000, 5},
		{1, 128, 1},
		{128, 128, 1},
		{129, 128, 2},
	}
	for _, tc := range tests {
		opts := &ShardingOptions{MaxCookieBytes: tc.budget}
		if got := opts.ShardCount(tc.encodedLen); got != tc.want {
			t.Errorf("ShardCount(%d, budget %d) = %d, want %d", tc.encodedLen, tc.budget, got, tc.want)
		}
	}

	// For real encoded sessions of several sizes, the emitted fragment count
	// and per-fragment value bound match the formula exactly.
	store := NewCookieStore([]byte("capacity-key-0123456789abcdef0123456789")).EnableSharding(4000)
	for _, size := range []int{100, 5000, 20000, 100000} {
		values := map[interface{}]interface{}{"blob": strings.Repeat("C", size)}
		encoded, err := securecookie.EncodeMulti(shardTestName, values, store.Codecs...)
		if err != nil {
			t.Fatalf("size %d encode: %v", size, err)
		}
		rec := NewRecorder()
		session := NewSession(store, shardTestName)
		session.Values = values
		if err := store.Save(httptest.NewRequest(http.MethodGet, "http://example.com/", nil), rec, session); err != nil {
			t.Fatalf("size %d save: %v", size, err)
		}
		fragNames := shardCookieNames(rec.Result().Cookies(), shardTestName)
		if len(encoded) <= 4000 {
			// Fits the budget: Save writes the canonical single cookie and
			// no fragment group.
			if len(fragNames) != 0 {
				t.Errorf("payload size %d: expected one canonical cookie, got fragments %v", size, fragNames)
			}
			if cs := rec.Result().Cookies(); len(cs) != 1 || cs[0].Name != shardTestName {
				t.Errorf("payload size %d: expected exactly the canonical cookie, got %v", size, shardTestCookieNames(cs))
			}
		} else {
			want := store.Sharding.ShardCount(len(encoded))
			if len(fragNames) != want {
				t.Errorf("payload size %d: emitted %d shards, formula predicts %d (encoded %d bytes)",
					size, len(fragNames), want, len(encoded))
			}
		}
		for _, c := range rec.Result().Cookies() {
			if strings.HasPrefix(c.Name, shardTestName+shardNameMarker) && len(c.Value) > 4000 {
				t.Errorf("payload size %d: fragment value %d > 4000", size, len(c.Value))
			}
		}
		t.Logf("payload value %6d B -> encoded %7d B -> %s",
			size, len(encoded), map[bool]string{true: "single cookie", false: "sharded"}[len(encoded) <= 4000])
	}

	// Documented conservative 4096 per-cookie check for a typical session
	// name (16 chars) and up to 999 shards: name + '=' + value must fit.
	const sessionNameLen = 16
	const budget = 3800
	worstName := shardFragmentName(strings.Repeat("n", sessionNameLen),
		strings.Repeat("a", shardGenBytes*2), 998, 999)
	if len(worstName)+1+budget > 4096 {
		t.Fatalf("documented budget %d does not keep worst-case cookie under 4096: name=%d total=%d",
			budget, len(worstName), len(worstName)+1+budget)
	}
}
