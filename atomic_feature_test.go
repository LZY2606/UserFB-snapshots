// Copyright 2026 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
)

// featureTestKey is a fixed 32-byte key shared by the TestFeature*
// centralized regression tests.
var featureTestKey = []byte("01234567890123456789012345678901")

// featureRecorderCookies parses all Set-Cookie headers currently recorded by
// w. It builds a fresh Response each time instead of using
// w.Result().Cookies(): some Go toolchains cache the Response returned by
// Result(), which would hide cookies appended after an earlier inspection
// of a reused recorder (the retry scenarios reuse one recorder).
func featureRecorderCookies(t *testing.T, w *httptest.ResponseRecorder) []*http.Cookie {
	t.Helper()
	resp := &http.Response{Header: w.Header()}
	return resp.Cookies()
}

// featureCookieByName returns the Set-Cookie with the given name recorded
// by the recorder, failing the test when it is absent.
func featureCookieByName(t *testing.T, w *httptest.ResponseRecorder, name string) *http.Cookie {
	t.Helper()
	for _, c := range featureRecorderCookies(t, w) {
		if c.Name == name {
			return c
		}
	}
	t.Fatalf("cookie %q not found; recorded Set-Cookie headers: %v",
		name, w.Header().Values("Set-Cookie"))
	return nil
}

// featureDecodeCookie runs the store's New against a request carrying c and
// returns the decoded session (no registry caching involved).
func featureDecodeCookie(t *testing.T, store *CookieStore, name string, c *http.Cookie) *Session {
	t.Helper()
	r := httptest.NewRequest("GET", "/", nil)
	r.AddCookie(c)
	session, err := store.New(r, name)
	if err != nil {
		t.Fatalf("decode cookie %q: %v", name, err)
	}
	return session
}

// featureAssertBatch compares a flash batch with the expected string values.
func featureAssertBatch(t *testing.T, got []interface{}, want ...string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("flash batch length = %d (%#v), want %d (%v)", len(got), got, len(want), want)
	}
	for i, w := range want {
		if got[i] != w {
			t.Fatalf("flash[%d] = %#v, want %q; full batch %#v", i, got[i], w, got)
		}
	}
}

// featurePresetHeaders records headers that must survive every atomic attempt.
func featurePresetHeaders(w *httptest.ResponseRecorder) {
	w.Header().Set("X-Preset-Header", "preset-value")
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	w.Header().Add("Set-Cookie", "preset-cookie=keep-me; Path=/")
}

func featureAssertPresetHeaders(t *testing.T, w *httptest.ResponseRecorder) {
	t.Helper()
	if got := w.Header().Get("X-Preset-Header"); got != "preset-value" {
		t.Errorf("preset header X-Preset-Header = %q, want preset-value", got)
	}
	if got := w.Header().Get("Content-Type"); got != "text/html; charset=utf-8" {
		t.Errorf("preset Content-Type = %q", got)
	}
	setCookies := w.Header().Values("Set-Cookie")
	if len(setCookies) != 1 || !strings.Contains(setCookies[0], "preset-cookie=keep-me") {
		t.Errorf("preset Set-Cookie must remain the only Set-Cookie header, got %v", setCookies)
	}
	if cookies := featureRecorderCookies(t, w); len(cookies) != 1 || cookies[0].Name != "preset-cookie" {
		t.Errorf("parsed cookies after failed atomic save = %+v, want only preset-cookie", cookies)
	}
}

// TestFeatureAtomicSaveTwoSessions is the happy path: two named CookieStore
// sessions are prepared together and both cookies are appended only after
// both encode successfully; preset response headers are preserved.
func TestFeatureAtomicSaveTwoSessions(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	r := httptest.NewRequest("GET", "/", nil)

	sessionOne, err := store.Get(r, "feature-one")
	if err != nil {
		t.Fatalf("Get feature-one: %v", err)
	}
	sessionTwo, err := store.Get(r, "feature-two")
	if err != nil {
		t.Fatalf("Get feature-two: %v", err)
	}
	sessionOne.Values["user"] = "alice"
	sessionOne.AddFlash("welcome")
	sessionTwo.Values["count"] = 7
	sessionTwo.Options.HttpOnly = true

	w := httptest.NewRecorder()
	// Preset response headers that must survive the atomic save untouched.
	w.Header().Set("X-Preset-Header", "preset-value")
	w.Header().Set("Content-Type", "text/html; charset=utf-8")

	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("SaveAtomic returned error: %v", err)
	}

	if got := w.Header().Get("X-Preset-Header"); got != "preset-value" {
		t.Errorf("preset header lost: %q", got)
	}
	if got := w.Header().Get("Content-Type"); got != "text/html; charset=utf-8" {
		t.Errorf("Content-Type lost: %q", got)
	}

	raw := w.Header().Values("Set-Cookie")
	if len(raw) != 2 {
		t.Fatalf("want exactly 2 Set-Cookie headers, got %d: %v", len(raw), raw)
	}
	cookies := featureRecorderCookies(t, w)
	if len(cookies) != 2 {
		t.Fatalf("recorded cookies = %d: %+v", len(cookies), cookies)
	}
	names := map[string]bool{}
	for _, c := range cookies {
		names[c.Name] = true
	}
	if !names["feature-one"] || !names["feature-two"] {
		t.Fatalf("recorded cookie names = %v, want feature-one and feature-two", names)
	}

	oneCookie := featureCookieByName(t, w, "feature-one")
	oneDecoded := featureDecodeCookie(t, store, "feature-one", oneCookie)
	if oneDecoded.Values["user"] != "alice" {
		t.Errorf("feature-one user = %#v, want alice", oneDecoded.Values["user"])
	}
	// No FlashView was taken, so the ordinary AddFlash batch is encoded and
	// readable on the next request (legacy flash lifecycle unchanged).
	if flashes := oneDecoded.Flashes(); len(flashes) != 1 || flashes[0] != "welcome" {
		t.Errorf("unread flash must be persisted, got %#v", flashes)
	}

	twoCookie := featureCookieByName(t, w, "feature-two")
	if !twoCookie.HttpOnly {
		t.Error("feature-two Options.HttpOnly was not applied to the cookie")
	}
	twoDecoded := featureDecodeCookie(t, store, "feature-two", twoCookie)
	if twoDecoded.Values["count"] != 7 {
		t.Errorf("feature-two count = %#v, want 7", twoDecoded.Values["count"])
	}
}

// TestFeatureAtomicOneGoodOneBad verifies the all-or-nothing guarantee when
// one session encodes fine and another holds an un-encodable value: no new
// Set-Cookie is appended and preset headers (including a pre-existing
// Set-Cookie) stay byte-for-byte; fixing the bad session and retrying the
// same request/recorder succeeds and appends the whole group.
func TestFeatureAtomicOneGoodOneBad(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	r := httptest.NewRequest("GET", "/", nil)

	good, err := store.Get(r, "good-session")
	if err != nil {
		t.Fatal(err)
	}
	bad, err := store.Get(r, "bad-session")
	if err != nil {
		t.Fatal(err)
	}
	good.Values["ok"] = "yes"
	bad.Values["unencodable"] = make(chan int)

	w := httptest.NewRecorder()
	featurePresetHeaders(w)

	err = SaveAtomic(r, w)
	if err == nil {
		t.Fatal("SaveAtomic must fail when a session value is not encodable")
	}
	if !strings.Contains(err.Error(), "bad-session") {
		t.Errorf("error should identify the failing session, got: %v", err)
	}
	featureAssertPresetHeaders(t, w)

	// Fix the failing value and retry within the same request and writer.
	delete(bad.Values, "unencodable")
	bad.Values["fixed"] = "now-ok"
	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("retry SaveAtomic after fix: %v", err)
	}

	raw := w.Header().Values("Set-Cookie")
	if len(raw) != 3 {
		t.Fatalf("after retry want preset + 2 session cookies (3), got %d: %v", len(raw), raw)
	}
	recorded := map[string]*http.Cookie{}
	for _, c := range featureRecorderCookies(t, w) {
		recorded[c.Name] = c
	}
	for _, name := range []string{"preset-cookie", "good-session", "bad-session"} {
		if recorded[name] == nil {
			t.Errorf("expected cookie %q after retry; have %v", name, recorded)
		}
	}
	badDecoded := featureDecodeCookie(t, store, "bad-session", recorded["bad-session"])
	if badDecoded.Values["fixed"] != "now-ok" {
		t.Errorf("fixed value not persisted: %#v", badDecoded.Values["fixed"])
	}
	goodDecoded := featureDecodeCookie(t, store, "good-session", recorded["good-session"])
	if goodDecoded.Values["ok"] != "yes" {
		t.Errorf("good session value lost: %#v", goodDecoded.Values["ok"])
	}
}

// TestFeatureFlashViewRetryAfterFailure exercises the confirmable flash
// view: a batch is read once, a new flash is appended afterwards, the save
// fails on the same session's bad value, the original batch stays readable
// through the view on retry, and the successful cookie drops the old batch
// while keeping the post-read flash for the next request.
func TestFeatureFlashViewRetryAfterFailure(t *testing.T) {
	store := NewCookieStore(featureTestKey)

	// Seed the request cookie with an existing flash batch.
	seedReq := httptest.NewRequest("GET", "/seed", nil)
	seedSession, err := store.Get(seedReq, "flashy")
	if err != nil {
		t.Fatal(err)
	}
	seedSession.AddFlash("old-one")
	seedSession.AddFlash("old-two")
	seedSession.Values["user"] = "alice"
	seedW := httptest.NewRecorder()
	if err := seedSession.Save(seedReq, seedW); err != nil {
		t.Fatalf("seed save: %v", err)
	}
	seedCookie := featureCookieByName(t, seedW, "flashy")

	// The request under test carries the seeded cookie.
	r := httptest.NewRequest("GET", "/dashboard", nil)
	r.AddCookie(seedCookie)
	session, err := store.Get(r, "flashy")
	if err != nil {
		t.Fatalf("Get flashy: %v", err)
	}

	// First view acquisition dequeues the batch; repeated acquisitions
	// return the same view and never dequeue again.
	view := session.FlashView()
	featureAssertBatch(t, view.Flashes(), "old-one", "old-two")
	if view.Key() != flashesKey {
		t.Errorf("default view key = %q, want %q", view.Key(), flashesKey)
	}
	if session.FlashView() != view {
		t.Error("repeated FlashView calls for the same key must return the same view")
	}
	if session.FlashView(flashesKey) != view {
		t.Error("explicit default key must resolve to the cached view")
	}
	if _, stillThere := session.Values[flashesKey]; stillThere {
		t.Error("the read flash group must be dequeued from Session.Values")
	}
	if view.Confirmed() {
		t.Error("view must not be confirmed before a successful commit")
	}

	// A flash appended after the read starts a fresh group.
	session.AddFlash("new-after-read")

	// Force preparation failure in the very same session.
	session.Values["bad"] = make(chan int)

	w := httptest.NewRecorder()
	w.Header().Set("X-Preset-Header", "flash-preset")
	if err := SaveAtomic(r, w); err == nil {
		t.Fatal("expected atomic save to fail on un-encodable value")
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Fatalf("failed atomic save must not append cookies, got %v", raw)
	}
	if got := w.Header().Get("X-Preset-Header"); got != "flash-preset" {
		t.Errorf("preset header changed to %q", got)
	}

	// The original batch is still readable from the view after failure.
	featureAssertBatch(t, view.Flashes(), "old-one", "old-two")
	if view.Confirmed() {
		t.Error("view must remain unconfirmed after a failed save")
	}

	// Fix and retry the same request and recorder.
	delete(session.Values, "bad")
	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("retry SaveAtomic: %v", err)
	}
	if !view.Confirmed() {
		t.Error("view must be confirmed after the successful atomic commit")
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 1 {
		t.Fatalf("want exactly one cookie after success, got %v", raw)
	}

	savedCookie := featureCookieByName(t, w, "flashy")
	next := featureDecodeCookie(t, store, "flashy", savedCookie)

	// Old read batch is gone; the post-read addition survived.
	nextFlashes := next.Flashes()
	featureAssertBatch(t, nextFlashes, "new-after-read")
	if next.Values["user"] != "alice" {
		t.Errorf("non-flash session value lost: %#v", next.Values["user"])
	}

	// A brand-new request carrying the saved cookie observes exactly the
	// post-read flash (and not the original batch).
	nextReq := httptest.NewRequest("GET", "/next", nil)
	nextReq.AddCookie(savedCookie)
	nextSession, err := store.Get(nextReq, "flashy")
	if err != nil {
		t.Fatalf("next-request Get: %v", err)
	}
	featureAssertBatch(t, nextSession.Flashes(), "new-after-read")

	// The view itself still reports the original batch for rendering.
	featureAssertBatch(t, view.Flashes(), "old-one", "old-two")
}

// TestFeatureFlashViewMultipleGroups covers several named flash groups in
// one session plus a flash group in a second session: each view is
// independent and idempotent, fully-read groups disappear, and groups with
// post-read additions keep only those additions.
func TestFeatureFlashViewMultipleGroups(t *testing.T) {
	store := NewCookieStore(featureTestKey)

	// Seed three flash groups plus a regular value.
	seedReq := httptest.NewRequest("GET", "/", nil)
	seed, err := store.Get(seedReq, "groups")
	if err != nil {
		t.Fatal(err)
	}
	seed.Values[flashesKey] = []interface{}{"d1", "d2"}
	seed.Values["notice"] = []interface{}{"n1"}
	seed.Values["alert"] = []interface{}{"a1", "a2", "a3"}
	seed.Values["keep"] = "kept"
	seedW := httptest.NewRecorder()
	if err := seed.Save(seedReq, seedW); err != nil {
		t.Fatalf("seed save: %v", err)
	}
	seedCookie := featureCookieByName(t, seedW, "groups")

	r := httptest.NewRequest("GET", "/", nil)
	r.AddCookie(seedCookie)
	groups, err := store.Get(r, "groups")
	if err != nil {
		t.Fatal(err)
	}

	viewDefault := groups.FlashView()
	viewNotice := groups.FlashView("notice")
	viewAlert := groups.FlashView("alert")
	if groups.FlashView() != viewDefault {
		t.Error("default view not cached")
	}
	if groups.FlashView("notice") != viewNotice {
		t.Error("notice view not cached")
	}
	if groups.FlashView("alert") != viewAlert {
		t.Error("alert view not cached")
	}
	featureAssertBatch(t, viewDefault.Flashes(), "d1", "d2")
	featureAssertBatch(t, viewNotice.Flashes(), "n1")
	featureAssertBatch(t, viewAlert.Flashes(), "a1", "a2", "a3")
	if viewDefault.Len() != 2 || viewNotice.Len() != 1 || viewAlert.Len() != 3 {
		t.Error("FlashView.Len reported wrong batch sizes")
	}
	if viewNotice.Key() != "notice" || viewAlert.Key() != "alert" {
		t.Error("FlashView.Key mismatch")
	}

	// A second session with its own flash group.
	other, err := store.Get(r, "other-group")
	if err != nil {
		t.Fatal(err)
	}
	other.Values[flashesKey] = []interface{}{"o-old"}
	otherView := other.FlashView()
	featureAssertBatch(t, otherView.Flashes(), "o-old")

	// Post-read additions: default and notice groups grow; alert is untouched.
	groups.AddFlash("d3")
	groups.AddFlash("n2", "notice")
	other.AddFlash("o-new")

	w := httptest.NewRecorder()
	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("SaveAtomic with multiple groups: %v", err)
	}
	if len(featureRecorderCookies(t, w)) != 2 {
		t.Fatalf("want cookies for groups and other-group, got %d",
			len(featureRecorderCookies(t, w)))
	}

	groupsCookie := featureCookieByName(t, w, "groups")
	decodedGroups := featureDecodeCookie(t, store, "groups", groupsCookie)
	if _, ok := decodedGroups.Values["alert"]; ok {
		t.Errorf("fully-read alert group must be removed, got %#v",
			decodedGroups.Values["alert"])
	}
	defaultBatch, ok := decodedGroups.Values[flashesKey].([]interface{})
	if !ok {
		t.Fatalf("default flash group has unexpected type %T",
			decodedGroups.Values[flashesKey])
	}
	featureAssertBatch(t, defaultBatch, "d3")
	noticeBatch, ok := decodedGroups.Values["notice"].([]interface{})
	if !ok {
		t.Fatalf("notice group has unexpected type %T", decodedGroups.Values["notice"])
	}
	featureAssertBatch(t, noticeBatch, "n2")
	if decodedGroups.Values["keep"] != "kept" {
		t.Errorf("regular value lost: %#v", decodedGroups.Values["keep"])
	}

	otherCookie := featureCookieByName(t, w, "other-group")
	decodedOther := featureDecodeCookie(t, store, "other-group", otherCookie)
	otherBatch, ok := decodedOther.Values[flashesKey].([]interface{})
	if !ok {
		t.Fatalf("other default group type %T", decodedOther.Values[flashesKey])
	}
	featureAssertBatch(t, otherBatch, "o-new")

	// Views keep the original batches and are confirmed.
	featureAssertBatch(t, viewDefault.Flashes(), "d1", "d2")
	featureAssertBatch(t, viewNotice.Flashes(), "n1")
	featureAssertBatch(t, viewAlert.Flashes(), "a1", "a2", "a3")
	featureAssertBatch(t, otherView.Flashes(), "o-old")
	for _, v := range []*FlashView{viewDefault, viewNotice, viewAlert, otherView} {
		if !v.Confirmed() {
			t.Error("all views should be confirmed after successful atomic save")
		}
	}
}

// featureUnsupportedStore is a Store that deliberately does not implement
// AtomicPreparer and counts every Save call.
type featureUnsupportedStore struct {
	saveCalls int
}

func (f *featureUnsupportedStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(f, name)
}

func (f *featureUnsupportedStore) New(r *http.Request, name string) (*Session, error) {
	session := NewSession(f, name)
	session.Options = &Options{Path: "/", MaxAge: 3600}
	session.IsNew = true
	return session, nil
}

func (f *featureUnsupportedStore) Save(r *http.Request, w http.ResponseWriter, s *Session) error {
	f.saveCalls++
	http.SetCookie(w, NewCookie(s.Name(), "unsupported-store-value", s.Options))
	return nil
}

// featureCountingPreparerStore wraps CookieStore and counts Prepare/Save
// invocations while exposing the AtomicPreparer capability.
type featureCountingPreparerStore struct {
	*CookieStore
	prepareCalls int
	saveCalls    int
}

func (f *featureCountingPreparerStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(f, name)
}

func (f *featureCountingPreparerStore) New(r *http.Request, name string) (*Session, error) {
	return f.CookieStore.New(r, name)
}

func (f *featureCountingPreparerStore) Prepare(r *http.Request, s *Session) (*PreparedSession, error) {
	f.prepareCalls++
	return f.CookieStore.Prepare(r, s)
}

func (f *featureCountingPreparerStore) Save(r *http.Request, w http.ResponseWriter, s *Session) error {
	f.saveCalls++
	return f.CookieStore.Save(r, w, s)
}

// TestFeatureAtomicUnsupportedStoreZeroCalls proves that a group containing a
// store without atomic-prepare support is refused with a clear error before
// any Store.Save (or even any Prepare) is invoked, and that response
// headers are untouched.
func TestFeatureAtomicUnsupportedStoreZeroCalls(t *testing.T) {
	cookieStore := NewCookieStore(featureTestKey)
	supported := &featureCountingPreparerStore{CookieStore: cookieStore}
	unsupported := &featureUnsupportedStore{}

	r := httptest.NewRequest("GET", "/", nil)

	s1, err := supported.Get(r, "supported-session")
	if err != nil {
		t.Fatal(err)
	}
	s1.Values["a"] = "b"
	s2, err := unsupported.Get(r, "unsupported-session")
	if err != nil {
		t.Fatal(err)
	}
	s2.Values["c"] = "d"

	w := httptest.NewRecorder()
	featurePresetHeaders(w)

	err = SaveAtomic(r, w)
	if err == nil {
		t.Fatal("SaveAtomic must refuse a store without AtomicPreparer")
	}
	if !strings.Contains(err.Error(), "does not support atomic preparation") {
		t.Fatalf("error should clearly explain the unsupported store, got: %v", err)
	}
	if unsupported.saveCalls != 0 {
		t.Errorf("unsupported Store.Save called %d times, want 0", unsupported.saveCalls)
	}
	if supported.saveCalls != 0 {
		t.Errorf("supported Store.Save called %d times, want 0", supported.saveCalls)
	}
	if supported.prepareCalls != 0 {
		t.Errorf("Prepare called %d times before the capability scan rejected the group, want 0",
			supported.prepareCalls)
	}
	featureAssertPresetHeaders(t, w)

	// The two-phase and Registry entry points refuse the same group too.
	registry := GetRegistry(r)
	if _, err := registry.PrepareAtomic(); err == nil {
		t.Error("Registry.PrepareAtomic should refuse the unsupported store")
	}
	if err := registry.SaveAtomic(httptest.NewRecorder()); err == nil {
		t.Error("Registry.SaveAtomic should refuse the unsupported store")
	}
	if unsupported.saveCalls != 0 {
		t.Errorf("unsupported Store.Save called after repeated attempts: %d", unsupported.saveCalls)
	}
}

// TestFeatureAtomicFilesystemStoreRefusedNoWrites documents that the
// built-in FilesystemStore is not an atomic preparer (its Save performs file
// writes): the atomic entry refuses it before any Save and creates no files.
func TestFeatureAtomicFilesystemStoreRefusedNoWrites(t *testing.T) {
	dir := t.TempDir()
	fsStore := NewFilesystemStore(dir, featureTestKey)

	r := httptest.NewRequest("GET", "/", nil)
	session, err := fsStore.Get(r, "fs-session")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["x"] = "y"

	w := httptest.NewRecorder()
	err = SaveAtomic(r, w)
	if err == nil {
		t.Fatal("FilesystemStore must be refused by the atomic entry (no prepare-without-side-effects)")
	}
	if !strings.Contains(err.Error(), "FilesystemStore") {
		t.Errorf("error should name the store type, got: %v", err)
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("no cookies may be written on refusal, got %v", raw)
	}
	entries, err := os.ReadDir(dir)
	if err != nil {
		t.Fatalf("read temp dir: %v", err)
	}
	if len(entries) != 0 {
		t.Errorf("atomic refusal must not perform filesystem writes, found entries: %v", entries)
	}
}

// TestFeatureAtomicPrepareCommitPhases exercises the explicit two-phase
// entry: PrepareAtomic encodes the group without touching the writer, and
// Commit appends all cookies afterwards.
func TestFeatureAtomicPrepareCommitPhases(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	r := httptest.NewRequest("GET", "/", nil)

	s1, err := store.Get(r, "phase-one")
	if err != nil {
		t.Fatal(err)
	}
	s1.Values["a"] = "1"
	s2, err := store.Get(r, "phase-two")
	if err != nil {
		t.Fatal(err)
	}
	s2.Values["b"] = "2"

	w := httptest.NewRecorder()
	batch, err := PrepareAtomic(r)
	if err != nil {
		t.Fatalf("PrepareAtomic: %v", err)
	}
	if batch.Len() != 2 || len(batch.Cookies()) != 2 {
		t.Fatalf("batch should contain 2 prepared cookies, len=%d cookies=%d",
			batch.Len(), len(batch.Cookies()))
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Fatalf("Prepare must not write Set-Cookie headers, got %v", raw)
	}

	if err := batch.Commit(w); err != nil {
		t.Fatalf("Commit: %v", err)
	}
	if cookies := featureRecorderCookies(t, w); len(cookies) != 2 {
		t.Fatalf("Commit should append 2 cookies, got %d", len(cookies))
	}
	if c := featureCookieByName(t, w, "phase-one"); c == nil {
		t.Error("phase-one cookie missing after commit")
	}
	if c := featureCookieByName(t, w, "phase-two"); c == nil {
		t.Error("phase-two cookie missing after commit")
	}

	// The AtomicSave alias entry point behaves identically.
	r2 := httptest.NewRequest("GET", "/", nil)
	a1, _ := store.Get(r2, "alias-one")
	a1.Values["z"] = 9
	w2 := httptest.NewRecorder()
	if err := AtomicSave(r2, w2); err != nil {
		t.Fatalf("AtomicSave alias: %v", err)
	}
	if cookies := featureRecorderCookies(t, w2); len(cookies) != 1 || cookies[0].Name != "alias-one" {
		t.Fatalf("AtomicSave alias did not write the expected cookie: %+v", cookies)
	}

	// Registry.AtomicSave alias likewise.
	r3 := httptest.NewRequest("GET", "/", nil)
	a2, _ := store.Get(r3, "alias-two")
	a2.Values["z"] = 9
	w3 := httptest.NewRecorder()
	if err := GetRegistry(r3).AtomicSave(w3); err != nil {
		t.Fatalf("Registry.AtomicSave alias: %v", err)
	}
	if cookies := featureRecorderCookies(t, w3); len(cookies) != 1 || cookies[0].Name != "alias-two" {
		t.Fatalf("Registry.AtomicSave alias did not write the expected cookie: %+v", cookies)
	}
}

// TestFeatureAtomicInvalidNameAndOptions covers the structural validation
// failure classes: invalid cookie name, out-of-range SameSite and nil
// options. In every case the writer is untouched.
func TestFeatureAtomicInvalidNameAndOptions(t *testing.T) {
	store := NewCookieStore(featureTestKey)

	// Invalid cookie name injected directly into the registry (Registry.Get
	// rejects such names up front, so register the session white-box).
	r := httptest.NewRequest("GET", "/", nil)
	registry := GetRegistry(r)
	badName := NewSession(store, "bad name!")
	badName.Options = &Options{Path: "/"}
	registry.sessions["bad name!"] = sessionInfo{s: badName}

	w := httptest.NewRecorder()
	w.Header().Set("X-Preset-Header", "kept")
	if err := SaveAtomic(r, w); err == nil {
		t.Fatal("invalid cookie name must fail atomic save")
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("invalid name must not produce cookies, got %v", raw)
	}
	if w.Header().Get("X-Preset-Header") != "kept" {
		t.Error("preset header modified after invalid-name failure")
	}

	// Invalid SameSite enum value.
	r2 := httptest.NewRequest("GET", "/", nil)
	badOptions, err := store.Get(r2, "bad-options")
	if err != nil {
		t.Fatal(err)
	}
	badOptions.Options = &Options{Path: "/", SameSite: http.SameSite(99)}
	w2 := httptest.NewRecorder()
	if err := SaveAtomic(r2, w2); err == nil {
		t.Fatal("invalid SameSite value must fail atomic save")
	}
	if raw := w2.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("invalid options must not produce cookies, got %v", raw)
	}

	// Path without a leading slash is rejected.
	r3 := httptest.NewRequest("GET", "/", nil)
	badPath, err := store.Get(r3, "bad-path")
	if err != nil {
		t.Fatal(err)
	}
	badPath.Options = &Options{Path: "relative-path"}
	w3 := httptest.NewRecorder()
	if err := SaveAtomic(r3, w3); err == nil {
		t.Fatal("path without leading slash must fail atomic save")
	}
	if raw := w3.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("invalid path must not produce cookies, got %v", raw)
	}

	// Nil options.
	r4 := httptest.NewRequest("GET", "/", nil)
	registry4 := GetRegistry(r4)
	nilOptions := NewSession(store, "nil-options")
	nilOptions.Options = nil
	registry4.sessions["nil-options"] = sessionInfo{s: nilOptions}
	w4 := httptest.NewRecorder()
	if err := SaveAtomic(r4, w4); err == nil {
		t.Fatal("nil Options must fail atomic save")
	}
	if raw := w4.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("nil options must not produce cookies, got %v", raw)
	}
}

// TestFeatureAtomicEmptyRegistryIsNoop ensures an atomic save with no
// registered sessions succeeds and writes nothing.
func TestFeatureAtomicEmptyRegistryIsNoop(t *testing.T) {
	r := httptest.NewRequest("GET", "/", nil)
	w := httptest.NewRecorder()
	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("empty registry atomic save: %v", err)
	}
	if raw := w.Header().Values("Set-Cookie"); len(raw) != 0 {
		t.Errorf("empty registry must not write cookies, got %v", raw)
	}
}
