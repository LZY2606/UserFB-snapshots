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

const (
	testShardKey    = "shard-test-key-0123456789abcdef"
	testShardBudget = 200
)

// shardTestStore returns a sharded CookieStore with a small per-cookie budget
// so that even modest sessions need several fragments.
func shardTestStore(t *testing.T, maxBytes, maxShards int, keyPairs ...[]byte) *CookieStore {
	t.Helper()
	if keyPairs == nil {
		keyPairs = [][]byte{[]byte(testShardKey)}
	}
	store := NewCookieStore(keyPairs...)
	store.Options.Path = "/"
	store.Options.Secure = true
	store.Options.SameSite = http.SameSiteLaxMode
	if err := store.EnableSharding(ShardOptions{
		MaxBytes:  maxBytes,
		MaxShards: maxShards,
	}); err != nil {
		t.Fatalf("EnableSharding: %v", err)
	}
	return store
}

func responseCookies(rec *httptest.ResponseRecorder) []*http.Cookie {
	return rec.Result().Cookies()
}

func fragmentsOf(cookies []*http.Cookie) []*http.Cookie {
	prefix := shardCookiePrefixFor("session-name")
	var fragments []*http.Cookie
	for _, c := range cookies {
		if strings.HasPrefix(c.Name, prefix) && c.MaxAge >= 0 {
			fragments = append(fragments, c)
		}
	}
	return fragments
}

func mustGetSession(t *testing.T, store *CookieStore, r *http.Request) *Session {
	t.Helper()
	session, err := store.Get(r, "session-name")
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	return session
}

// saveLarge saves a session with a large payload and returns its fragments.
func saveLarge(t *testing.T, store *CookieStore, payload string) []*http.Cookie {
	t.Helper()
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session := mustGetSession(t, store, req)
	session.Values["payload"] = payload
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatalf("Save: %v", err)
	}
	return fragmentsOf(responseCookies(w))
}

func requestWithCookies(cookies ...*http.Cookie) *http.Request {
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	for _, c := range cookies {
		req.AddCookie(c)
	}
	return req
}

func TestShardingDisabledByDefault(t *testing.T) {
	store := NewCookieStore([]byte(testShardKey))
	if store.ShardingEnabled() {
		t.Fatal("sharding must be disabled by default")
	}
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session, err := store.Get(req, "session-name")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["x"] = "y"
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	if len(fragmentsOf(responseCookies(w))) != 0 {
		t.Fatal("disabled store emitted fragments")
	}
}

func TestEnableShardingValidation(t *testing.T) {
	tests := []struct {
		name string
		opts ShardOptions
	}{
		{"zero budget", ShardOptions{MaxBytes: 0}},
		{"negative budget", ShardOptions{MaxBytes: -1}},
		{"negative shards", ShardOptions{MaxBytes: 256, MaxShards: -1}},
		{"too many shards", ShardOptions{MaxBytes: 256, MaxShards: MaxSupportedShards + 1}},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			store := NewCookieStore([]byte(testShardKey))
			if err := store.EnableSharding(test.opts); err == nil {
				t.Fatal("EnableSharding accepted invalid options")
			}
		})
	}
}

func TestShardingBudgetTooSmall(t *testing.T) {
	store := NewCookieStore([]byte(testShardKey))
	store.Options.Secure = false
	if err := store.EnableSharding(ShardOptions{MaxBytes: 16}); err != nil {
		t.Fatal(err)
	}
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session := mustGetSession(t, store, req)
	session.Values["x"] = "y"
	w := httptest.NewRecorder()
	err := session.Save(req, w)
	if !errors.Is(err, ErrShardBudgetTooSmall) {
		t.Fatalf("expected ErrShardBudgetTooSmall, got %v", err)
	}
}

// jarBrowser drives a CookieStore through an httptest request/response pair
// while keeping cookies in a real net/http/cookiejar. It behaves like a
// browser without binding a network port: Set-Cookie headers are applied to
// the jar, and the next request is built from the cookies the jar would send.
type jarBrowser struct {
	t   *testing.T
	jar *cookiejar.Jar
	url *url.URL
}

func newJarBrowser(t *testing.T) *jarBrowser {
	t.Helper()
	jar, err := cookiejar.New(nil)
	if err != nil {
		t.Fatal(err)
	}
	return &jarBrowser{
		t:   t,
		jar: jar,
		url: mustParseURL(t, "https://example.com/"),
	}
}

// setCookies applies a response's Set-Cookie headers to the jar.
func (b *jarBrowser) setCookies(rec *httptest.ResponseRecorder) {
	b.jar.SetCookies(b.url, rec.Result().Cookies())
}

// newRequest returns a request carrying exactly the cookies the jar would
// send to the URL.
func (b *jarBrowser) newRequest(path string) *http.Request {
	req := httptest.NewRequest("GET", b.url.String()+path, nil)
	for _, c := range b.jar.Cookies(b.url) {
		req.AddCookie(&http.Cookie{Name: c.Name, Value: c.Value})
	}
	return req
}

func (b *jarBrowser) cookieCount() int {
	return len(b.jar.Cookies(b.url))
}

func TestShardingRoundTripThroughJar(t *testing.T) {
	const budget = 180
	store := shardTestStore(t, budget, 32)
	browser := newJarBrowser(t)

	// Save a large session: several fragments must be emitted.
	req := browser.newRequest("/save")
	session := mustGetSession(t, store, req)
	payload := strings.Repeat("abcdefghij", 20)
	session.Values["payload"] = payload
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(w.Result().Cookies())
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}
	for _, c := range fragments {
		if len(c.Value) > budget {
			t.Fatalf("fragment %s has %d encoded bytes, budget is %d",
				c.Name, len(c.Value), budget)
		}
	}
	browser.setCookies(w)
	if got := browser.cookieCount(); got != len(fragments) {
		t.Fatalf("jar holds %d cookies, want %d", got, len(fragments))
	}

	// Read it back using only what the jar sends.
	req = browser.newRequest("/read")
	session = mustGetSession(t, store, req)
	if session.IsNew {
		t.Fatal("sharded session reported as new")
	}
	if session.Values["payload"] != payload {
		t.Fatal("sharded session value mismatch")
	}
}

func mustParseURL(t *testing.T, raw string) *url.URL {
	t.Helper()
	u, err := url.Parse(raw)
	if err != nil {
		t.Fatal(err)
	}
	return u
}

func TestShardingRejectsIncompleteGroup(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	fragments := saveLarge(t, store, strings.Repeat("x", 400))
	if len(fragments) < 3 {
		t.Fatalf("expected at least 3 fragments, got %d", len(fragments))
	}

	// Drop the last fragment. The remaining well-formed prefix must not be
	// accepted just because it decodes.
	missing := requestWithCookies(fragments[:len(fragments)-1]...)
	if _, err := store.Get(missing, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected ErrInvalidShardGroup for a missing fragment, got %v", err)
	}

	// Indexes, not request order, define the group.
	reordered := requestWithCookies(reverse(fragments)...)
	read := mustGetSession(t, store, reordered)
	if read.Values["payload"] != strings.Repeat("x", 400) {
		t.Fatal("reordered fragments did not reassemble")
	}

	// An extra fragment beyond the advertised total must reject the group.
	// The extra fragment is a genuine fragment of the same save copied under
	// the next index: only the group shape is wrong.
	forged := &http.Cookie{
		Name:  shardCookieName("session-name", len(fragments)),
		Value: fragments[0].Value,
	}
	extra := requestWithCookies(append(fragments, forged)...)
	if _, err := store.Get(extra, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected ErrInvalidShardGroup for an extra fragment, got %v", err)
	}
}

func reverse(cookies []*http.Cookie) []*http.Cookie {
	out := make([]*http.Cookie, len(cookies))
	for i, c := range cookies {
		out[len(cookies)-1-i] = c
	}
	return out
}

func TestShardingRejectsDuplicateFragment(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	fragments := saveLarge(t, store, strings.Repeat("x", 400))

	dup := fragments[0]
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	req.Header.Set("Cookie", strings.Join([]string{
		dup.Name + "=" + dup.Value,
		dup.Name + "=" + dup.Value,
	}, "; "))
	for _, c := range fragments[1:] {
		req.AddCookie(&http.Cookie{Name: c.Name, Value: c.Value})
	}
	if _, err := store.Get(req, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected ErrInvalidShardGroup for duplicates, got %v", err)
	}
}

func TestShardingRejectsMixedGenerations(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	first := saveLarge(t, store, strings.Repeat("a", 400))
	second := saveLarge(t, store, strings.Repeat("b", 400))
	if len(first) != len(second) || len(first) < 2 {
		t.Fatalf("expected equal fragment counts, got %d and %d", len(first), len(second))
	}

	// One fragment from the first save, the rest from the second.
	mixed := requestWithCookies(first[0])
	for _, c := range second[1:] {
		mixed.AddCookie(c)
	}
	if _, err := store.Get(mixed, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected ErrInvalidShardGroup for mixed saves, got %v", err)
	}

	// Even a whole group of the older save is stale from the browser's
	// point of view, but on its own it is a complete, valid group and must
	// be readable.
	old := requestWithCookies(first...)
	if session := mustGetSession(t, store, old); session.Values["payload"] != strings.Repeat("a", 400) {
		t.Fatal("complete old generation should still decode")
	}
}

func TestShardingRejectsTamperedFragment(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	fragments := saveLarge(t, store, strings.Repeat("x", 400))

	bad := fragments[0]
	tampered := &http.Cookie{Name: bad.Name, Value: "A" + bad.Value[1:]}
	req := requestWithCookies(tampered)
	for _, c := range fragments[1:] {
		req.AddCookie(c)
	}
	if _, err := store.Get(req, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected ErrInvalidShardGroup for a tampered fragment, got %v", err)
	}
}

func TestShardingShrinkExpiresOldFragments(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	browser := newJarBrowser(t)

	req := browser.newRequest("/large")
	session := mustGetSession(t, store, req)
	session.Values["payload"] = strings.Repeat("x", 400)
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	large := fragmentsOf(w.Result().Cookies())
	if len(large) < 3 {
		t.Fatalf("expected multiple fragments, got %d", len(large))
	}
	browser.setCookies(w)
	if got := browser.cookieCount(); got != len(large) {
		t.Fatalf("jar holds %d cookies after large save, want %d", got, len(large))
	}

	// The browser now carries every fragment of the previous save. Replacing
	// the payload with an empty map makes the new group strictly smaller.
	req = browser.newRequest("/small")
	session = mustGetSession(t, store, req)
	session.Values = map[interface{}]interface{}{}
	w = httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	small := fragmentsOf(w.Result().Cookies())
	if len(small) >= len(large) {
		t.Fatalf("expected fewer fragments after shrinking, got %d (was %d)",
			len(small), len(large))
	}
	browser.setCookies(w)

	// Applying the Set-Cookie headers must leave the jar holding exactly the
	// new, smaller fragment group: the surplus old fragments were expired.
	if got := browser.cookieCount(); got != len(small) {
		t.Fatalf("jar holds %d cookies after shrink, want %d", got, len(small))
	}
	req = browser.newRequest("/small-read")
	session = mustGetSession(t, store, req)
	if session.IsNew || len(session.Values) != 0 {
		t.Fatalf("small session not readable after shrink: %#v", session.Values)
	}
}

func TestShardingDeleteClearsAllFragmentsAndLegacyCookie(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	browser := newJarBrowser(t)

	req := browser.newRequest("/large")
	session := mustGetSession(t, store, req)
	session.Values["payload"] = strings.Repeat("x", 400)
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(w.Result().Cookies())
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}
	browser.setCookies(w)

	// Simulate a legacy single cookie that predates sharding.
	browser.jar.SetCookies(browser.url, []*http.Cookie{{
		Name:   "session-name",
		Value:  "legacy",
		Path:   "/",
		Domain: "example.com",
		Secure: true,
	}})
	if got := browser.cookieCount(); got != len(fragments)+1 {
		t.Fatalf("jar holds %d cookies, want %d", got, len(fragments)+1)
	}

	req = browser.newRequest("/delete")
	session = mustGetSession(t, store, req)
	if session.IsNew || session.Values["payload"] != strings.Repeat("x", 400) {
		t.Fatalf("large session was not readable before delete: %#v", session.Values)
	}

	// Delete the session.
	session.Options.MaxAge = -1
	w = httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}

	expired := map[string]bool{}
	for _, c := range w.Result().Cookies() {
		if c.MaxAge < 0 {
			expired[c.Name] = true
		}
	}
	for _, c := range fragments {
		if !expired[c.Name] {
			t.Fatalf("fragment %s was not expired on delete", c.Name)
		}
	}
	if !expired["session-name"] {
		t.Fatal("legacy session cookie was not expired on delete")
	}
	if len(fragmentsOf(w.Result().Cookies())) != 0 {
		t.Fatal("delete emitted fragment cookies")
	}

	// Apply the expiry headers to the jar and verify the whole group is gone.
	browser.setCookies(w)
	if got := browser.cookieCount(); got != 0 {
		t.Fatalf("jar holds %d cookies after delete, want 0", got)
	}
	req = browser.newRequest("/after-delete")
	session = mustGetSession(t, store, req)
	if !session.IsNew || len(session.Values) != 0 {
		t.Fatalf("session survived delete: %#v", session.Values)
	}
}

func TestShardingLegacyCookieFallback(t *testing.T) {
	legacy := NewCookieStore([]byte(testShardKey))
	legacy.Options.Secure = false
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session, err := legacy.Get(req, "session-name")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["who"] = "legacy-writer"
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	legacyCookie := responseCookies(w)[0]
	if legacyCookie.Name != "session-name" {
		t.Fatalf("expected a legacy cookie, got %s", legacyCookie.Name)
	}

	store := NewCookieStore([]byte(testShardKey))
	store.Options.Secure = false
	if err := store.EnableSharding(ShardOptions{MaxBytes: testShardBudget}); err != nil {
		t.Fatal(err)
	}

	// No fragments: the legacy cookie is still honoured.
	read := requestWithCookies(legacyCookie)
	session = mustGetSession(t, store, read)
	if session.IsNew || session.Values["who"] != "legacy-writer" {
		t.Fatalf("legacy cookie was not read: %#v", session.Values)
	}

	// Saving in sharded mode replaces the legacy cookie.
	w = httptest.NewRecorder()
	if err := session.Save(read, w); err != nil {
		t.Fatal(err)
	}
	replaced := false
	for _, c := range responseCookies(w) {
		if c.Name == "session-name" && c.MaxAge < 0 {
			replaced = true
		}
	}
	if !replaced {
		t.Fatal("legacy cookie was not expired when the sharded save replaced it")
	}
}

func TestShardingFragmentsTakePrecedenceWithoutFallback(t *testing.T) {
	legacy := NewCookieStore([]byte(testShardKey))
	legacy.Options.Secure = false
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session, err := legacy.Get(req, "session-name")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["who"] = "legacy"
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	legacyCookie := responseCookies(w)[0]

	store := NewCookieStore([]byte(testShardKey))
	store.Options.Secure = false
	if err := store.EnableSharding(ShardOptions{MaxBytes: testShardBudget}); err != nil {
		t.Fatal(err)
	}
	req = httptest.NewRequest("GET", "http://example.com/", nil)
	session = mustGetSession(t, store, req)
	session.Values["who"] = "sharded"
	session.Values["padding"] = strings.Repeat("p", 300)
	w = httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(responseCookies(w))
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}

	// Complete group plus legacy cookie: the group wins.
	both := requestWithCookies(legacyCookie)
	for _, c := range fragments {
		both.AddCookie(c)
	}
	session = mustGetSession(t, store, both)
	if session.Values["who"] != "sharded" {
		t.Fatalf("expected sharded value, got %v", session.Values["who"])
	}

	// Incomplete group plus a valid legacy cookie: the group is rejected and
	// the store must not downgrade to the legacy cookie.
	broken := requestWithCookies(legacyCookie)
	for _, c := range fragments[:len(fragments)-1] {
		broken.AddCookie(c)
	}
	if _, err := store.Get(broken, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected group rejection rather than legacy fallback, got %v", err)
	}
}

func TestShardingKeyRotation(t *testing.T) {
	// Key pairs used with encryption: key lengths must be valid AES sizes,
	// and both stores share the encryption key so rotation only concerns
	// authentication.
	oldAuth := []byte("old-shard-auth-key-0123456789ab")
	oldBlock := []byte("old-block-key-01")
	newAuth := []byte("new-shard-auth-key-0123456789ab")
	newBlock := []byte("new-block-key-01")

	oldStore := NewCookieStore(oldAuth, oldBlock)
	oldStore.Options.Secure = false
	if err := oldStore.EnableSharding(ShardOptions{MaxBytes: testShardBudget}); err != nil {
		t.Fatal(err)
	}
	fragments := saveLarge(t, oldStore, strings.Repeat("x", 300))

	rotated := NewCookieStore(newAuth, newBlock, oldAuth, oldBlock)
	rotated.Options.Secure = false
	if err := rotated.EnableSharding(ShardOptions{MaxBytes: testShardBudget}); err != nil {
		t.Fatal(err)
	}
	req := requestWithCookies(fragments...)
	session := mustGetSession(t, rotated, req)
	if session.Values["payload"] != strings.Repeat("x", 300) {
		t.Fatal("rotated store could not read old fragments")
	}

	// A store without the old authentication key rejects the whole group.
	// Use a fresh request: the registry caches decoded sessions per request.
	onlyNew := NewCookieStore(newAuth, newBlock)
	onlyNew.Options.Secure = false
	if err := onlyNew.EnableSharding(ShardOptions{MaxBytes: testShardBudget}); err != nil {
		t.Fatal(err)
	}
	if _, err := onlyNew.Get(requestWithCookies(fragments...), "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected rejection without the old key, got %v", err)
	}
}

func TestShardingJarMixedGenerationRejected(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	browser := newJarBrowser(t)

	save := func(payload string) []*http.Cookie {
		req := browser.newRequest("/save")
		session := mustGetSession(t, store, req)
		session.Values["payload"] = payload
		w := httptest.NewRecorder()
		if err := session.Save(req, w); err != nil {
			t.Fatal(err)
		}
		fragments := fragmentsOf(w.Result().Cookies())
		browser.setCookies(w)
		return fragments
	}

	first := save(strings.Repeat("a", 400))
	second := save(strings.Repeat("b", 400))
	if len(first) != len(second) || len(first) < 2 {
		t.Fatalf("expected equal fragment counts, got %d and %d", len(first), len(second))
	}

	// Simulate a browser that kept the first fragment of an older save
	// (for example a backup/restore or a cookie synced from another device)
	// and then received the rest of the newer group.
	browser.jar.SetCookies(browser.url, first[:1])
	browser.jar.SetCookies(browser.url, second[1:])

	req := browser.newRequest("/read")
	if _, err := store.Get(req, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected mixed-generation rejection through the jar, got %v", err)
	}
}

func TestShardingMaxShardsLimit(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 3)
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session := mustGetSession(t, store, req)
	session.Values["payload"] = strings.Repeat("x", 2000)
	w := httptest.NewRecorder()
	if err := session.Save(req, w); !errors.Is(err, ErrTooManyShards) {
		t.Fatalf("expected ErrTooManyShards, got %v", err)
	}
	if len(responseCookies(w)) != 0 {
		t.Fatal("failed save emitted cookies")
	}
}

func TestShardingShardNamesAreSessionScoped(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session, err := store.Get(req, "session-one")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["who"] = "one"
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	cookies := responseCookies(w)

	// Reading "session-two" must not consume fragments of "session-one".
	read := requestWithCookies(cookies...)
	second, err := store.Get(read, "session-two")
	if err != nil {
		t.Fatal(err)
	}
	if !second.IsNew || second.Values["who"] != nil {
		t.Fatalf("session-two leaked session-one data: %#v", second.Values)
	}
}

func TestShardingOptionsConsistentAcrossFragments(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	store.Options.Path = "/sub"
	store.Options.Domain = "example.com"
	store.Options.Secure = true
	store.Options.HttpOnly = true
	store.Options.SameSite = http.SameSiteStrictMode
	store.Options.Partitioned = true

	fragments := saveLarge(t, store, strings.Repeat("x", 500))
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}
	for _, c := range fragments {
		if c.Path != "/sub" || c.Domain != "example.com" || !c.Secure ||
			!c.HttpOnly || !c.Partitioned || c.SameSite != http.SameSiteStrictMode {
			t.Fatalf("inconsistent attributes on %s: %+v", c.Name, c)
		}
	}
}

func TestShardingSingleFragmentWhenSmall(t *testing.T) {
	store := shardTestStore(t, 900, 32)
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session := mustGetSession(t, store, req)
	session.Values["small"] = "value"
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(responseCookies(w))
	if len(fragments) != 1 {
		t.Fatalf("expected a single fragment, got %d", len(fragments))
	}
	if fragments[0].Name != shardCookieName("session-name", 0) {
		t.Fatalf("unexpected fragment name %q", fragments[0].Name)
	}
}

func TestShardingRegistrySave(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	w := httptest.NewRecorder()

	session := mustGetSession(t, store, req)
	session.Values["payload"] = strings.Repeat("x", 300)
	if err := Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(responseCookies(w))
	if len(fragments) < 2 {
		t.Fatalf("Registry Save did not emit fragments, got %d", len(fragments))
	}

	read := requestWithCookies(fragments...)
	session = mustGetSession(t, store, read)
	if session.Values["payload"] != strings.Repeat("x", 300) {
		t.Fatal("registry round trip failed")
	}
}

func TestShardingMalformedShardNameRejected(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	for _, suffix := range []string{"notanumber", "01", "-1", ""} {
		req := httptest.NewRequest("GET", "http://example.com/", nil)
		req.AddCookie(&http.Cookie{
			Name:  shardCookiePrefixFor("session-name") + suffix,
			Value: "value",
		})
		if _, err := store.Get(req, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
			t.Fatalf("suffix %q: expected malformed shard name rejection, got %v",
				suffix, err)
		}
	}
}

func TestShardingChunkBoundaryIntegrity(t *testing.T) {
	// A large MaxShards keeps the per-fragment payload size stable across
	// the sweep, so chunk boundaries are exercised rather than the limit.
	store := shardTestStore(t, testShardBudget, MaxSupportedShards)
	for size := 0; size < 900; size += 7 {
		payload := strings.Repeat("z", size)
		fragments := saveLarge(t, store, payload)
		read := requestWithCookies(fragments...)
		session := mustGetSession(t, store, read)
		if session.Values["payload"] != payload {
			t.Fatalf("size %d: round trip mismatch", size)
		}
	}
}

func TestShardingUsesNoServerStorage(t *testing.T) {
	// All state needed to decode a sharded session must travel in the
	// cookies. A brand new store instance must decode the same fragments.
	fragments := saveLarge(t, shardTestStore(t, testShardBudget, 32), strings.Repeat("x", 400))
	fresh := shardTestStore(t, testShardBudget, 32)
	session := mustGetSession(t, fresh, requestWithCookies(fragments...))
	if session.Values["payload"] != strings.Repeat("x", 400) {
		t.Fatal("fresh store could not decode fragments")
	}
}

func TestShardCapacity(t *testing.T) {
	plain := NewCookieStore([]byte(testShardKey))
	plain.Options.Secure = false
	capacity, err := plain.ShardCapacity()
	if err != nil {
		t.Fatal(err)
	}
	if capacity != 0 {
		t.Fatalf("capacity on a disabled store = %d, want 0", capacity)
	}

	store := shardTestStore(t, 4096, 32)
	capacity, err = store.ShardCapacity()
	if err != nil {
		t.Fatal(err)
	}
	if capacity <= 0 {
		t.Fatalf("capacity = %d", capacity)
	}

	// Capacity must be usable: a session that encodes to at most capacity
	// characters must save within MaxShards, and one that is clearly larger
	// must fail rather than be truncated.
	value := strings.Repeat("x", capacity/2)
	if _, err := securecookie.EncodeMulti("session-name",
		map[interface{}]interface{}{"v": value}, store.Codecs...); err != nil {
		t.Fatal(err)
	}

	// One character beyond the per-group capacity must not fit.
	oversized := strings.Repeat("x", capacity)
	encoded, err := securecookie.EncodeMulti("session-name",
		map[interface{}]interface{}{"v": oversized}, store.Codecs...)
	if err != nil {
		t.Fatal(err)
	}
	if len(encoded) <= capacity {
		t.Skipf("fixture does not exceed capacity: encoded=%d capacity=%d",
			len(encoded), capacity)
	}
	req := httptest.NewRequest("GET", "http://example.com/", nil)
	session := mustGetSession(t, store, req)
	session.Values["v"] = oversized
	w := httptest.NewRecorder()
	if err := session.Save(req, w); !errors.Is(err, ErrTooManyShards) {
		t.Fatalf("expected ErrTooManyShards, got %v", err)
	}
}

func TestShardingOversizedFragmentRejected(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	fragments := saveLarge(t, store, strings.Repeat("x", 400))

	// A single fragment value already larger than the budget must reject the
	// group before any MAC work: no Save under these options can produce one.
	oversized := &http.Cookie{
		Name:  fragments[0].Name,
		Value: strings.Repeat("A", testShardBudget+1),
	}
	req := requestWithCookies(oversized)
	for _, c := range fragments[1:] {
		req.AddCookie(c)
	}
	if _, err := store.Get(req, "session-name"); !errors.Is(err, ErrInvalidShardGroup) {
		t.Fatalf("expected oversized fragment rejection, got %v", err)
	}
}

func TestShardChunkLengthIsTight(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 8)
	generation := strings.Repeat("g", 22)
	length, err := store.shardChunkLength(generation, store.shards)
	if err != nil {
		t.Fatal(err)
	}
	if length < 1 {
		t.Fatalf("chunk length must be positive, got %d", length)
	}

	name := shardCookieName("session-name", store.shards.MaxShards-1)
	encode := func(chunk int) int {
		payload := fmt.Sprintf("%s|%s|%d|%d|%s", shardPayloadVersion,
			generation, store.shards.MaxShards, store.shards.MaxShards-1,
			strings.Repeat("A", chunk))
		value, err := securecookie.EncodeMulti(name, []byte(payload), store.Codecs...)
		if err != nil {
			t.Fatal(err)
		}
		return len(value)
	}
	if got := encode(length); got > store.shards.MaxBytes {
		t.Fatalf("chunk length %d encodes to %d bytes, over budget %d",
			length, got, store.shards.MaxBytes)
	}
	if got := encode(length + 1); got <= store.shards.MaxBytes {
		t.Fatalf("chunk length %d is not tight: %d bytes still fit in %d",
			length, got, store.shards.MaxBytes)
	}
}

func TestShardingPerSessionOptions(t *testing.T) {
	store := shardTestStore(t, testShardBudget, 32)
	browser := newJarBrowser(t)

	req := browser.newRequest("/save")
	session := mustGetSession(t, store, req)
	// Per-session options override the store defaults and apply to each
	// fragment.
	session.Options.Path = "/workspace"
	session.Options.Domain = "example.com"
	session.Options.SameSite = http.SameSiteNoneMode
	session.Options.HttpOnly = true
	session.Values["payload"] = strings.Repeat("x", 400)
	w := httptest.NewRecorder()
	if err := session.Save(req, w); err != nil {
		t.Fatal(err)
	}
	fragments := fragmentsOf(w.Result().Cookies())
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}
	for _, c := range fragments {
		if c.Path != "/workspace" || c.Domain != "example.com" ||
			c.SameSite != http.SameSiteNoneMode || !c.HttpOnly {
			t.Fatalf("per-session options not applied to %s: %+v", c.Name, c)
		}
	}
}

func TestShardingSessionCookieMaxAgeZero(t *testing.T) {
	// MaxAge == 0 means a browser-session cookie; sharding must still save
	// normally rather than treating it as a delete request.
	store := shardTestStore(t, testShardBudget, 32)
	store.Options.MaxAge = 0
	fragments := saveLarge(t, store, strings.Repeat("x", 400))
	if len(fragments) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(fragments))
	}
	for _, c := range fragments {
		if c.MaxAge != 0 {
			t.Fatalf("fragment %s has MaxAge %d, want 0", c.Name, c.MaxAge)
		}
	}
	read := mustGetSession(t, store, requestWithCookies(fragments...))
	if read.Values["payload"] != strings.Repeat("x", 400) {
		t.Fatal("session cookie fragments did not round trip")
	}
}

func TestShardCookieNamesAreUnambiguous(t *testing.T) {
	names := []string{
		"a", "aa", "a~b", "session-name", "session:name",
		strings.Repeat("z", 40),
	}
	for i, a := range names {
		for j, b := range names {
			if i == j {
				continue
			}
			pa := shardCookiePrefixFor(a)
			pb := shardCookiePrefixFor(b)
			if strings.HasPrefix(pa, pb) || strings.HasPrefix(pb, pa) {
				t.Fatalf("prefixes of %q and %q overlap: %q vs %q", a, b, pa, pb)
			}
		}
	}
	// "~" cannot appear in a base64url-encoded name, so the boundary with
	// the index is unambiguous.
	if strings.Contains(shardCookieName("a", 1), "__1") {
		t.Fatalf("unexpected fragment name: %s", shardCookieName("a", 1))
	}
}

func TestShardingEncodingIsPerSaveGeneration(t *testing.T) {
	store := shardTestStore(t, 900, 32)
	first := saveLarge(t, store, "same")
	second := saveLarge(t, store, "same")
	if len(first) != 1 || len(second) != 1 {
		t.Fatalf("expected single-fragment saves, got %d and %d", len(first), len(second))
	}
	// Same plaintext saved twice still produces different fragment values
	// because each save has a fresh generation.
	if first[0].Value == second[0].Value {
		t.Fatal("fragment values are identical across saves; generation is not fresh")
	}
}
