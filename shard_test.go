// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"errors"
	"fmt"
	"net/http"
	"net/http/cookiejar"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"

	"github.com/gorilla/securecookie"
)

// testKey is a deterministic 32-byte authentication key used by the tests.
var testKey = []byte("0123456789abcdef0123456789abcdef")

const testSessionName = "session"

// newShardTestStore builds a CookieStore with sharding enabled and a small
// per-cookie budget so even modest payloads need several fragments.
func newShardTestStore(t *testing.T, budget int) *CookieStore {
	t.Helper()
	store := NewCookieStore(testKey)
	store.Options.Secure = false
	store.Options.SameSite = http.SameSiteLaxMode
	if err := store.EnableSharding(budget); err != nil {
		t.Fatalf("EnableSharding(%d): %v", budget, err)
	}
	return store
}

// setCookieHeader turns parsed cookies back into a request Cookie header.
func setCookieHeader(req *http.Request, cookies []*http.Cookie) {
	parts := make([]string, len(cookies))
	for i, c := range cookies {
		parts[i] = (&http.Cookie{Name: c.Name, Value: c.Value}).String()
	}
	req.Header.Set("Cookie", strings.Join(parts, "; "))
}

// saveAndReadCookies saves a session and returns every Set-Cookie emitted.
func saveAndReadCookies(t *testing.T, store *CookieStore, session *Session) []*http.Cookie {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	w := httptest.NewRecorder()
	if err := store.Save(req, w, session); err != nil {
		t.Fatalf("Save: %v", err)
	}
	return w.Result().Cookies()
}

// requestWithCookies builds a request carrying the given cookies. Only the
// name=value pair is sent, mirroring how browsers echo cookies back.
func requestWithCookies(cookies []*http.Cookie) *http.Request {
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	for _, c := range cookies {
		req.AddCookie(&http.Cookie{Name: c.Name, Value: c.Value})
	}
	return req
}

// bigValue returns a payload of n bytes wrapped in a session values map.
func bigValue(n int) map[interface{}]interface{} {
	return map[interface{}]interface{}{
		"data": strings.Repeat("x", n),
	}
}

// TestEnableShardingValidation checks the explicit opt-in and budget bounds.
func TestEnableShardingValidation(t *testing.T) {
	store := NewCookieStore(testKey)
	if store.shardEnabled {
		t.Fatal("sharding must be off by default")
	}
	if err := store.EnableSharding(minShardCookieBudget - 1); !errors.Is(err, errShardBudgetTooSmall) {
		t.Fatalf("got %v, want errShardBudgetTooSmall", err)
	}
	if err := store.EnableSharding(maxShardCookieBudget + 1); !errors.Is(err, errShardBudgetTooLarge) {
		t.Fatalf("got %v, want errShardBudgetTooLarge", err)
	}
	if err := store.EnableSharding(0); err != nil {
		t.Fatalf("default budget: %v", err)
	}
	if !store.shardEnabled || store.shardBudget != DefaultShardCookieBudget {
		t.Fatalf("got enabled=%v budget=%d", store.shardEnabled, store.shardBudget)
	}
}

// TestShardDisabledKeepsLegacyBehavior proves the default store still emits
// exactly one legacy cookie for a normal-sized session.
func TestShardDisabledKeepsLegacyBehavior(t *testing.T) {
	store := NewCookieStore(testKey)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values["foo"] = "bar"

	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) != 1 || cookies[0].Name != testSessionName {
		t.Fatalf("want one legacy cookie, got %v", cookies)
	}

	reloaded, err := store.New(requestWithCookies(cookies), testSessionName)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	if reloaded.IsNew || reloaded.Values["foo"] != "bar" {
		t.Fatalf("legacy round trip failed: %#v", reloaded.Values)
	}
}

// TestShardedLargeSessionRoundTrip covers splitting, reassembly and the byte
// budget for a payload that needs several fragments.
func TestShardedLargeSessionRoundTrip(t *testing.T) {
	const budget = 700
	store := newShardTestStore(t, budget)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(1500)

	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) < 2 {
		t.Fatalf("expected several fragment cookies, got %d", len(cookies))
	}
	for _, c := range cookies {
		if !strings.HasPrefix(c.Name, testSessionName+shardSeparator) {
			t.Fatalf("unexpected non-fragment cookie %q", c.Name)
		}
		if size := len(c.Name) + 1 + len(c.Value); size > budget {
			t.Fatalf("cookie %q is %d bytes, budget is %d", c.Name, size, budget)
		}
	}

	reloaded, err := store.New(requestWithCookies(cookies), testSessionName)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	if reloaded.IsNew {
		t.Fatal("reloaded sharded session must not be new")
	}
	if got := reloaded.Values["data"].(string); len(got) != 1500 {
		t.Fatalf("data length = %d, want 1500", len(got))
	}
}

// TestShardBudgetRespectedAcrossSizes sweeps payload sizes and verifies that
// every emitted cookie always stays within the configured budget.
func TestShardBudgetRespectedAcrossSizes(t *testing.T) {
	const budget = 512
	store := newShardTestStore(t, budget)
	for _, n := range []int{1, 100, 500, 1000, 3000, 6000} {
		session := NewSession(store, testSessionName)
		session.Options = store.Options
		session.Values = bigValue(n)
		cookies := saveAndReadCookies(t, store, session)
		for _, c := range cookies {
			if size := len(c.Name) + 1 + len(c.Value); size > budget {
				t.Fatalf("payload %d: cookie %q is %d bytes, budget %d",
					n, c.Name, size, budget)
			}
		}
		reloaded, err := store.New(requestWithCookies(cookies), testSessionName)
		if err != nil {
			t.Fatalf("payload %d: New: %v", n, err)
		}
		if got := len(reloaded.Values["data"].(string)); got != n {
			t.Fatalf("payload %d: reloaded length %d", n, got)
		}
	}
}

// TestShardSmallSessionUsesLegacyCookie makes sure a value that fits stays on
// the single-cookie wire format.
func TestShardSmallSessionUsesLegacyCookie(t *testing.T) {
	store := newShardTestStore(t, DefaultShardCookieBudget)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values["foo"] = "bar"

	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) != 1 || cookies[0].Name != testSessionName {
		t.Fatalf("want one legacy cookie, got %v", cookies)
	}
}

// TestShardReadsLegacyCookieFromNonShardedStore guarantees backward
// compatibility: a cookie written with sharding disabled still loads once
// sharding is enabled.
func TestShardReadsLegacyCookieFromNonShardedStore(t *testing.T) {
	legacy := NewCookieStore(testKey)
	legacy.Options.Secure = false
	session := NewSession(legacy, testSessionName)
	session.Options = legacy.Options
	session.Values["foo"] = "bar"
	cookies := saveAndReadCookies(t, legacy, session)

	sharded := newShardTestStore(t, DefaultShardCookieBudget)
	reloaded, err := sharded.New(requestWithCookies(cookies), testSessionName)
	if err != nil {
		t.Fatalf("legacy cookie rejected after enabling sharding: %v", err)
	}
	if reloaded.IsNew || reloaded.Values["foo"] != "bar" {
		t.Fatalf("legacy round trip failed: %#v", reloaded.Values)
	}
}

// collectShardCookies returns only the fragment cookies, keyed by index.
func collectShardCookies(t *testing.T, cookies []*http.Cookie) map[int]*http.Cookie {
	t.Helper()
	out := make(map[int]*http.Cookie)
	for _, c := range cookies {
		if !strings.HasPrefix(c.Name, testSessionName+shardSeparator) {
			continue
		}
		var index int
		if _, err := fmt.Sscanf(c.Name, testSessionName+shardSeparator+"%d", &index); err != nil {
			t.Fatalf("bad fragment name %q: %v", c.Name, err)
		}
		out[index] = c
	}
	return out
}

// TestShardMissingFragmentRejectsWholeGroup ensures a truncated prefix is not
// accepted just because its pieces are individually valid.
func TestShardMissingFragmentRejectsWholeGroup(t *testing.T) {
	store := newShardTestStore(t, 600)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, store, session)
	shards := collectShardCookies(t, cookies)
	if len(shards) < 3 {
		t.Fatalf("test needs >= 3 fragments, got %d", len(shards))
	}

	delete(shards, len(shards)-1)
	incomplete := make([]*http.Cookie, 0, len(shards))
	for _, c := range shards {
		incomplete = append(incomplete, c)
	}
	if _, err := store.New(requestWithCookies(incomplete), testSessionName); !errors.Is(err, errShardIncompleteGroup) {
		t.Fatalf("got %v, want errShardIncompleteGroup", err)
	}
}

// TestShardDuplicateFragmentRejectsWholeGroup rejects repeated fragment
// cookies instead of silently picking one.
func TestShardDuplicateFragmentRejectsWholeGroup(t *testing.T) {
	store := newShardTestStore(t, 600)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, store, session)

	dup := append([]*http.Cookie{}, cookies...)
	dup = append(dup, cookies[0])
	if _, err := store.New(requestWithCookies(dup), testSessionName); !errors.Is(err, errShardDuplicateCookie) {
		t.Fatalf("got %v, want errShardDuplicateCookie", err)
	}
}

// TestShardMixedGenerationsRejectsWholeGroup mixes fragments from two
// different saves; the mismatched generation id must reject the whole group.
func TestShardMixedGenerationsRejectsWholeGroup(t *testing.T) {
	store := newShardTestStore(t, 600)

	save := func(marker string) map[int]*http.Cookie {
		session := NewSession(store, testSessionName)
		session.Options = store.Options
		// Same-length payloads so both saves declare the same total.
		session.Values = bigValue(2000)
		session.Values["marker"] = marker
		cookies := saveAndReadCookies(t, store, session)
		return collectShardCookies(t, cookies)
	}
	genA := save("AAAA")
	genB := save("BBBB")
	if len(genA) != len(genB) {
		t.Fatalf("test setup: totals differ %d vs %d", len(genA), len(genB))
	}

	mixed := []*http.Cookie{genA[0]}
	for i := 1; i < len(genB); i++ {
		mixed = append(mixed, genB[i])
	}
	if _, err := store.New(requestWithCookies(mixed), testSessionName); !errors.Is(err, errShardMixedGroup) {
		t.Fatalf("got %v, want errShardMixedGroup", err)
	}
}

// TestShardTamperedFragmentRejectsWholeGroup checks that editing one
// fragment invalidates its HMAC and the group is refused.
func TestShardTamperedFragmentRejectsWholeGroup(t *testing.T) {
	store := newShardTestStore(t, 600)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, store, session)

	cookies[0].Value = flipBase64Char(cookies[0].Value)
	if _, err := store.New(requestWithCookies(cookies), testSessionName); !errors.Is(err, errShardBadFragment) {
		t.Fatalf("got %v, want errShardBadFragment", err)
	}
}

// TestShardIndexMismatchRejectsGroup forges a validly signed fragment whose
// envelope index does not match its cookie name.
func TestShardIndexMismatchRejectsGroup(t *testing.T) {
	store := newShardTestStore(t, 600)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, store, session)
	shards := collectShardCookies(t, cookies)
	if len(shards) < 2 {
		t.Fatal("need at least two fragments")
	}

	// Decode fragment #1 to learn the generation and total, then re-sign the
	// same envelope under cookie name #0.
	var real cookieFragment
	if err := securecookie.DecodeMulti(shards[1].Name, shards[1].Value,
		&real, store.Codecs...); err != nil {
		t.Fatalf("decode reference fragment: %v", err)
	}
	forgedName := shardName(testSessionName, 0)
	forgedValue, err := securecookie.EncodeMulti(forgedName, real, store.Codecs...)
	if err != nil {
		t.Fatalf("forge fragment: %v", err)
	}

	forged := make([]*http.Cookie, 0, len(cookies))
	for _, c := range cookies {
		if c.Name != shards[0].Name {
			forged = append(forged, c)
		}
	}
	forged = append(forged, &http.Cookie{Name: forgedName, Value: forgedValue})

	if _, err := store.New(requestWithCookies(forged), testSessionName); !errors.Is(err, errShardIndexMismatch) {
		t.Fatalf("got %v, want errShardIndexMismatch", err)
	}
}

// flipBase64Char changes one character of a base64url value into another
// valid base64url character so decoding proceeds but the HMAC fails.
func flipBase64Char(v string) string {
	b := []byte(v)
	for i, ch := range b {
		switch ch {
		case 'A':
			b[i] = 'B'
			return string(b)
		case 'B':
			b[i] = 'A'
			return string(b)
		}
	}
	b[0] = 'A'
	return string(b)
}

// TestShardNoDowngradeWhenShardsBroken verifies that a broken fragment group
// is not ignored in favor of a valid legacy single cookie sent alongside it.
func TestShardNoDowngradeWhenShardsBroken(t *testing.T) {
	store := newShardTestStore(t, 600)

	// A valid legacy cookie.
	legacySession := NewSession(store, testSessionName)
	legacySession.Options = store.Options
	legacySession.Values["foo"] = "bar"
	legacyCookies := saveAndReadCookies(t, store, legacySession)

	// A valid sharded group, from which we then drop one fragment.
	bigSession := NewSession(store, testSessionName)
	bigSession.Options = store.Options
	bigSession.Values = bigValue(2000)
	bigCookies := saveAndReadCookies(t, store, bigSession)
	bigCookies = bigCookies[:len(bigCookies)-1]

	req := requestWithCookies(append(legacyCookies, bigCookies...))
	if _, err := store.New(req, testSessionName); err == nil {
		t.Fatal("expected whole-group rejection, got silent downgrade to legacy cookie")
	}
}

// TestShardKeyRotation proves old fragments still validate after a key
// rotation, and fail once the old key is removed.
func TestShardKeyRotation(t *testing.T) {
	oldStore := newShardTestStore(t, 600)
	session := NewSession(oldStore, testSessionName)
	session.Options = oldStore.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, oldStore, session)

	newKey := []byte("fedcba9876543210fedcba9876543210")
	// Explicit nil block keys keep both entries hash-only codecs so the
	// second pair can validate cookies signed with the retired key.
	rotated := NewCookieStore(newKey, nil, testKey, nil)
	rotated.Options.Secure = false
	if err := rotated.EnableSharding(600); err != nil {
		t.Fatal(err)
	}
	reloaded, err := rotated.New(requestWithCookies(cookies), testSessionName)
	if err != nil {
		t.Fatalf("rotated store rejected old fragments: %v", err)
	}
	if len(reloaded.Values["data"].(string)) != 2000 {
		t.Fatal("rotated store returned wrong payload")
	}

	removed := NewCookieStore(newKey)
	removed.Options.Secure = false
	if err := removed.EnableSharding(600); err != nil {
		t.Fatal(err)
	}
	if _, err := removed.New(requestWithCookies(cookies), testSessionName); err == nil {
		t.Fatal("store without the old key must reject old fragments")
	}
}

// TestShardUniformAttributes checks Path, Domain, SameSite and Secure on every
// fragment, including the expiration cookies.
func TestShardUniformAttributes(t *testing.T) {
	store := newShardTestStore(t, 600)
	store.Options.Path = "/app"
	store.Options.Domain = "example.com"
	store.Options.SameSite = http.SameSiteStrictMode
	store.Options.Secure = true
	store.Options.HttpOnly = true

	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(2000)
	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) < 2 {
		t.Fatalf("want fragments, got %d", len(cookies))
	}
	for _, c := range cookies {
		if c.Path != "/app" || c.Domain != "example.com" ||
			c.SameSite != http.SameSiteStrictMode || !c.Secure || !c.HttpOnly {
			t.Fatalf("fragment %q has mismatched attributes: %+v", c.Name, c)
		}
	}

	// Expiration cookies must carry the same attributes.
	req := requestWithCookies(cookies)
	w := httptest.NewRecorder()
	deleted := NewSession(store, testSessionName)
	deleted.Options = store.Options
	deleted.Options.MaxAge = -1
	if err := store.Save(req, w, deleted); err != nil {
		t.Fatalf("delete save: %v", err)
	}
	for _, c := range w.Result().Cookies() {
		if c.Path != "/app" || c.Domain != "example.com" ||
			c.SameSite != http.SameSiteStrictMode || !c.Secure || !c.HttpOnly ||
			c.MaxAge != -1 {
			t.Fatalf("deletion cookie %q has mismatched attributes: %+v", c.Name, c)
		}
	}
}

// shardJarServer drives the store through the real net/http/cookiejar using
// httptest.NewRecorder, which models browser cookie storage (overwrite,
// expiry and path/domain scoping) without opening a network socket.
type shardJarServer struct {
	handler http.Handler
	jar     http.CookieJar
	store   *CookieStore
	url     *url.URL
}

func newCookieJar(t *testing.T) *cookiejar.Jar {
	t.Helper()
	jar, err := cookiejar.New(nil)
	if err != nil {
		t.Fatalf("cookiejar: %v", err)
	}
	return jar
}

func newShardJarServerWithStore(t *testing.T, store *CookieStore) *shardJarServer {
	t.Helper()
	srv := &shardJarServer{store: store}
	srv.handler = http.HandlerFunc(srv.handle)
	srv.jar = newCookieJar(t)
	parsed, err := url.Parse("http://example.com/")
	if err != nil {
		t.Fatal(err)
	}
	srv.url = parsed
	return srv
}

func newShardJarServer(t *testing.T, budget int) *shardJarServer {
	t.Helper()
	store := NewCookieStore(testKey)
	store.Options.Secure = false
	store.Options.SameSite = http.SameSiteLaxMode
	store.Options.Path = "/"
	if err := store.EnableSharding(budget); err != nil {
		t.Fatal(err)
	}
	return newShardJarServerWithStore(t, store)
}

func (s *shardJarServer) handle(w http.ResponseWriter, r *http.Request) {
	session, err := s.store.Get(r, testSessionName)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}
	switch r.URL.Query().Get("op") {
	case "big":
		session.Values = bigValue(2500)
	case "small":
		session.Values = map[interface{}]interface{}{"foo": "bar"}
	case "delete":
		session.Options.MaxAge = -1
	case "read":
		// No mutation.
	}
	if err := session.Save(r, w); err != nil {
		http.Error(w, err.Error(), http.StatusInternalServerError)
	}
}

// get performs one request/response round trip, first injecting the cookies
// currently held by the jar and then storing every Set-Cookie back into it.
func (s *shardJarServer) get(t *testing.T, op string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(http.MethodGet, "/?op="+op, nil)
	for _, c := range s.jar.Cookies(s.url) {
		req.AddCookie(c)
	}
	w := httptest.NewRecorder()
	s.handler.ServeHTTP(w, req)
	if w.Code != http.StatusOK {
		t.Fatalf("op=%s status %d: %s", op, w.Code, w.Body.String())
	}
	s.jar.SetCookies(s.url, w.Result().Cookies())
	return w
}

func (s *shardJarServer) jarCookies(t *testing.T) []*http.Cookie {
	t.Helper()
	return s.jar.Cookies(s.url)
}

func cookieNames(cookies []*http.Cookie) []string {
	names := make([]string, len(cookies))
	for i, c := range cookies {
		names[i] = c.Name
	}
	return names
}

func hasCookie(cookies []*http.Cookie, name string) bool {
	for _, c := range cookies {
		if c.Name == name {
			return true
		}
	}
	return false
}

// TestShardJarLargeToSmall drives the full browser flow: a large session
// creates fragments, a later small save collapses back to one legacy cookie
// and expires every leftover fragment.
func TestShardJarLargeToSmall(t *testing.T) {
	srv := newShardJarServer(t, 700)

	srv.get(t, "big")
	afterBig := srv.jarCookies(t)
	if len(afterBig) < 2 {
		t.Fatalf("big save: expected fragments, got %v", cookieNames(afterBig))
	}
	if hasCookie(afterBig, testSessionName) {
		t.Fatal("big save must not keep a legacy cookie")
	}

	w := srv.get(t, "small")
	// The response must explicitly retire the previous fragments.
	expired := 0
	for _, sc := range w.Result().Cookies() {
		if strings.HasPrefix(sc.Name, testSessionName+shardSeparator) && sc.MaxAge < 0 {
			expired++
		}
	}
	if expired != len(afterBig) {
		t.Fatalf("expired %d fragments, want %d", expired, len(afterBig))
	}

	afterSmall := srv.jarCookies(t)
	if len(afterSmall) != 1 || afterSmall[0].Name != testSessionName {
		t.Fatalf("small save: want only the legacy cookie, got %v",
			cookieNames(afterSmall))
	}

	// A subsequent read must decode the small session through the jar.
	srv.get(t, "read")
	if got := srv.jarCookies(t); len(got) != 1 {
		t.Fatalf("read after shrink: unexpected cookies %v", cookieNames(got))
	}
}

// TestShardJarLogout verifies that deleting a sharded session expires the
// legacy cookie and every fragment.
func TestShardJarLogout(t *testing.T) {
	srv := newShardJarServer(t, 700)

	srv.get(t, "big")
	big := srv.jarCookies(t)
	if len(big) < 2 {
		t.Fatalf("expected fragments, got %v", cookieNames(big))
	}

	w := srv.get(t, "delete")
	deletionCookies := w.Result().Cookies()
	// The big save left only fragment cookies; each present cookie must be
	// expired, and no deletion is emitted for cookies the jar does not hold.
	if len(deletionCookies) != len(big) {
		t.Fatalf("delete emitted %d cookies, want %d",
			len(deletionCookies), len(big))
	}
	for _, c := range deletionCookies {
		if c.MaxAge >= 0 {
			t.Fatalf("deletion cookie %q must be expired, MaxAge=%d", c.Name, c.MaxAge)
		}
	}
	if left := srv.jarCookies(t); len(left) != 0 {
		t.Fatalf("jar still holds %v after logout", cookieNames(left))
	}

	// The next request starts from an empty session.
	srv.get(t, "read")
	if got := srv.jarCookies(t); len(got) != 1 || got[0].Name != testSessionName {
		t.Fatalf("post-logout request should start fresh, got %v", cookieNames(got))
	}
}

// TestShardJarMixedGenerations simulates a browser presenting fragments from
// two saves at once (for example because some expiration cookies were lost);
// the server must reject the request rather than merge them.
func TestShardJarMixedGenerations(t *testing.T) {
	store := newShardTestStore(t, 700)
	// Two jars sharing one store model the same browser capturing two saves.
	srvA := newShardJarServerWithStore(t, store)
	srvB := newShardJarServerWithStore(t, store)

	srvA.get(t, "big")
	srvB.get(t, "big")
	shardsA := collectShardCookies(t, srvA.jarCookies(t))
	shardsB := collectShardCookies(t, srvB.jarCookies(t))

	mixed := []*http.Cookie{shardsA[0]}
	for i := 1; i < len(shardsB); i++ {
		mixed = append(mixed, shardsB[i])
	}

	req := httptest.NewRequest(http.MethodGet, "/?op=read", nil)
	setCookieHeader(req, mixed)
	w := httptest.NewRecorder()
	srvB.handler.ServeHTTP(w, req)
	if w.Code != http.StatusBadRequest {
		t.Fatalf("mixed generations: got status %d, want %d",
			w.Code, http.StatusBadRequest)
	}
}

// TestShardPrefersValidShardsOverLegacyCookie locks the selection order: when
// both a complete valid fragment group and a legacy cookie are sent, the
// fragments win.
func TestShardPrefersValidShardsOverLegacyCookie(t *testing.T) {
	store := newShardTestStore(t, 600)

	legacySession := NewSession(store, testSessionName)
	legacySession.Options = store.Options
	legacySession.Values["foo"] = "bar"
	legacyCookies := saveAndReadCookies(t, store, legacySession)

	bigSession := NewSession(store, testSessionName)
	bigSession.Options = store.Options
	bigSession.Values = bigValue(2000)
	bigCookies := saveAndReadCookies(t, store, bigSession)

	reloaded, err := store.New(requestWithCookies(append(legacyCookies, bigCookies...)),
		testSessionName)
	if err != nil {
		t.Fatalf("valid shard group rejected: %v", err)
	}
	if reloaded.IsNew {
		t.Fatal("reloaded session must not be new")
	}
	// The sharded payload, not the small legacy value, must have won.
	if got := reloaded.Values["data"].(string); len(got) != 2000 {
		t.Fatalf("legacy cookie took precedence; want sharded data, got %#v",
			reloaded.Values)
	}
}

// TestShardRegistryAndSessionSaveUnchanged exercises the public Get/Save and
// Registry entry points to confirm their signatures and behavior are intact.
func TestShardRegistryAndSessionSaveUnchanged(t *testing.T) {
	store := newShardTestStore(t, 600)
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	w := httptest.NewRecorder()

	session, err := store.Get(req, testSessionName)
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	session.Values = bigValue(2000)
	if err := session.Save(req, w); err != nil {
		t.Fatalf("Session.Save: %v", err)
	}
	if len(w.Result().Cookies()) < 2 {
		t.Fatal("Session.Save did not emit fragments")
	}

	// Registry.Save must also work unchanged for another request.
	req2 := requestWithCookies(w.Result().Cookies())
	w2 := httptest.NewRecorder()
	session2, err := store.Get(req2, testSessionName)
	if err != nil {
		t.Fatalf("reload via registry: %v", err)
	}
	session2.Values["extra"] = "value"
	if err := Save(req2, w2); err != nil {
		t.Fatalf("Registry Save: %v", err)
	}
	reloaded, err := store.New(requestWithCookies(w2.Result().Cookies()), testSessionName)
	if err != nil {
		t.Fatalf("final reload: %v", err)
	}
	if reloaded.Values["extra"] != "value" {
		t.Fatalf("registry round trip lost data: %#v", reloaded.Values)
	}
}

// TestShardWithEncryptionKeys exercises an authenticated and encrypted store
// (AES block key in addition to the hash key) end to end.
func TestShardWithEncryptionKeys(t *testing.T) {
	blockKey := []byte("1234567890abcdef") // 16 bytes -> AES-128
	store := NewCookieStore(testKey, blockKey)
	store.Options.Secure = false
	if err := store.EnableSharding(600); err != nil {
		t.Fatal(err)
	}

	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Values = bigValue(3000)
	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) < 2 {
		t.Fatalf("want fragments with an encrypted store, got %d", len(cookies))
	}
	// Encrypted fragments must not leak the plaintext payload.
	for _, c := range cookies {
		if strings.Contains(c.Value, "xxxx") {
			t.Fatalf("fragment %q appears to contain plaintext", c.Name)
		}
	}

	reloaded, err := store.New(requestWithCookies(cookies), testSessionName)
	if err != nil {
		t.Fatalf("encrypted shard round trip: %v", err)
	}
	if got := len(reloaded.Values["data"].(string)); got != 3000 {
		t.Fatalf("encrypted shard length = %d, want 3000", got)
	}
}

// TestShardMalformedFragmentName rejects a fragment whose suffix is not an
// index instead of misreading it as part of another session.
func TestShardMalformedFragmentName(t *testing.T) {
	store := newShardTestStore(t, 600)
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	req.AddCookie(&http.Cookie{
		Name:  testSessionName + shardSeparator + "abc",
		Value: "x",
	})

	if _, err := store.New(req, testSessionName); !errors.Is(err, errShardMalformedName) {
		t.Fatalf("got %v, want errShardMalformedName", err)
	}
}

// TestShardOutOfRangeEnvelope forges a validly signed envelope whose index is
// outside its declared total.
func TestShardOutOfRangeEnvelope(t *testing.T) {
	store := newShardTestStore(t, 600)
	forgedName := shardName(testSessionName, 1)
	value, err := securecookie.EncodeMulti(forgedName,
		cookieFragment{Generation: 42, Index: 1, Total: 1, Data: "z"},
		store.Codecs...)
	if err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest(http.MethodGet, "http://example.com/", nil)
	req.AddCookie(&http.Cookie{Name: forgedName, Value: value})

	if _, err := store.New(req, testSessionName); !errors.Is(err, errShardIndexOutOfRange) {
		t.Fatalf("got %v, want errShardIndexOutOfRange", err)
	}
}

// TestShardGenerationChangesPerSave confirms two saves never reuse a
// generation id, which is what makes mixed-generation groups detectable.
func TestShardGenerationChangesPerSave(t *testing.T) {
	store := newShardTestStore(t, 600)
	save := func() uint64 {
		session := NewSession(store, testSessionName)
		session.Options = store.Options
		session.Values = bigValue(2000)
		cookies := saveAndReadCookies(t, store, session)
		var fragment cookieFragment
		first := cookies[0]
		if err := securecookie.DecodeMulti(first.Name, first.Value,
			&fragment, store.Codecs...); err != nil {
			t.Fatal(err)
		}
		return fragment.Generation
	}
	g1, g2 := save(), save()
	if g1 == g2 {
		t.Fatalf("generation id reused across saves: %d", g1)
	}
}

// TestShardJarLegacyToShardedTransition verifies that growing a session from
// one legacy cookie to fragments expires the legacy cookie in the browser jar
// and that subsequent reads use the fragments.
func TestShardJarLegacyToShardedTransition(t *testing.T) {
	srv := newShardJarServer(t, 700)

	srv.get(t, "small")
	small := srv.jarCookies(t)
	if len(small) != 1 || small[0].Name != testSessionName {
		t.Fatalf("small save: want one legacy cookie, got %v", cookieNames(small))
	}

	w := srv.get(t, "big")
	// The legacy cookie must be expired as part of moving to fragments.
	var expiredLegacy bool
	for _, c := range w.Result().Cookies() {
		if c.Name == testSessionName && c.MaxAge < 0 {
			expiredLegacy = true
		}
	}
	if !expiredLegacy {
		t.Fatal("transition to sharding did not expire the legacy cookie")
	}
	afterBig := srv.jarCookies(t)
	if hasCookie(afterBig, testSessionName) {
		t.Fatal("legacy cookie still present after moving to fragments")
	}
	if len(afterBig) < 2 {
		t.Fatalf("expected fragments after big save, got %v", cookieNames(afterBig))
	}

	// A read through the jar must reassemble the large session without error.
	srv.get(t, "read")
	if got := srv.jarCookies(t); len(got) < 2 {
		t.Fatalf("read after transition lost fragments: %v", cookieNames(got))
	}
}

// TestShardMaxAgeZeroIsSessionCookie ensures MaxAge 0 (browser-session cookie)
// is not treated as a deletion when sharding.
func TestShardMaxAgeZeroIsSessionCookie(t *testing.T) {
	store := newShardTestStore(t, 600)
	session := NewSession(store, testSessionName)
	session.Options = store.Options
	session.Options.MaxAge = 0
	session.Values = bigValue(2000)

	cookies := saveAndReadCookies(t, store, session)
	if len(cookies) < 2 {
		t.Fatalf("want fragments, got %d", len(cookies))
	}
	for _, c := range cookies {
		if c.MaxAge < 0 {
			t.Fatalf("fragment %q unexpectedly expired with MaxAge %d", c.Name, c.MaxAge)
		}
	}
	if _, err := store.New(requestWithCookies(cookies), testSessionName); err != nil {
		t.Fatalf("MaxAge 0 shard round trip: %v", err)
	}
}
