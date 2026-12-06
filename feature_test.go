// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"errors"
	"net/http"
	"net/http/httptest"
	"testing"
)

var featureTestKey = []byte("01234567890123456789012345678901")

// newFeatureRequest returns a fresh request/recorder pair where the
// recorder already carries a preset ordinary header and a preset
// Set-Cookie header, so every test can assert that untouched responses keep
// their original headers byte for byte.
func newFeatureRequest(t *testing.T) (*http.Request, *httptest.ResponseRecorder) {
	t.Helper()
	r := httptest.NewRequest(http.MethodGet, "/", nil)
	w := httptest.NewRecorder()
	w.Header().Set("X-Preset", "keep-me")
	w.Header().Add("Set-Cookie", "preset=1; Path=/")
	return r, w
}

func setCookieNames(cookies []*http.Cookie) map[string]bool {
	names := make(map[string]bool, len(cookies))
	for _, c := range cookies {
		names[c.Name] = true
	}
	return names
}

// TestFeatureAtomicSaveTwoSessions covers the happy path: two named
// CookieStore sessions are encoded first and committed together, while the
// headers the response already carried remain in place.
func TestFeatureAtomicSaveTwoSessions(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	r, w := newFeatureRequest(t)

	s1, err := store.Get(r, "session-one")
	if err != nil {
		t.Fatalf("Get session-one: %v", err)
	}
	s1.Values["foo"] = "bar"
	s2, err := store.Get(r, "session-two")
	if err != nil {
		t.Fatalf("Get session-two: %v", err)
	}
	s2.Values["n"] = 42

	if err := AtomicSave(r, w); err != nil {
		t.Fatalf("AtomicSave: %v", err)
	}

	cookies := w.Result().Cookies()
	if got := len(cookies); got != 3 {
		t.Fatalf("expected preset cookie plus 2 session cookies, got %d: %v", got, cookies)
	}
	names := setCookieNames(cookies)
	for _, want := range []string{"preset", "session-one", "session-two"} {
		if !names[want] {
			t.Errorf("missing cookie %q in %v", want, names)
		}
	}
	if got := w.Header().Get("X-Preset"); got != "keep-me" {
		t.Errorf("preset header changed: %q", got)
	}

	// The committed values must round-trip through a follow-up request.
	r2 := httptest.NewRequest(http.MethodGet, "/", nil)
	for _, c := range cookies {
		if c.Name != "preset" {
			r2.AddCookie(c)
		}
	}
	got1, err := store.Get(r2, "session-one")
	if err != nil {
		t.Fatalf("reload session-one: %v", err)
	}
	if got1.Values["foo"] != "bar" {
		t.Errorf("session-one foo = %v, want bar", got1.Values["foo"])
	}
	got2, err := store.Get(r2, "session-two")
	if err != nil {
		t.Fatalf("reload session-two: %v", err)
	}
	if got2.Values["n"] != 42 {
		t.Errorf("session-two n = %v, want 42", got2.Values["n"])
	}
}

// TestFeatureAtomicSaveBadEncoding proves the all-or-nothing guarantee: one
// unencodable session must not leak any of the batch's cookies, and every
// pre-existing response header must survive untouched.
func TestFeatureAtomicSaveBadEncoding(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	r, w := newFeatureRequest(t)

	good, err := store.Get(r, "good-session")
	if err != nil {
		t.Fatalf("Get good-session: %v", err)
	}
	good.Values["ok"] = "yes"
	bad, err := store.Get(r, "bad-session")
	if err != nil {
		t.Fatalf("Get bad-session: %v", err)
	}
	// channels cannot be gob-encoded.
	bad.Values["boom"] = make(chan int)

	err = AtomicSave(r, w)
	if err == nil {
		t.Fatal("expected encoding error, got nil")
	}
	var atomicErr *AtomicSaveError
	if !errors.As(err, &atomicErr) {
		t.Fatalf("error %v is not *AtomicSaveError", err)
	}
	if atomicErr.SessionName != "bad-session" {
		t.Errorf("SessionName = %q, want bad-session", atomicErr.SessionName)
	}

	cookies := w.Result().Cookies()
	if len(cookies) != 1 || cookies[0].Name != "preset" {
		t.Fatalf("response must keep only the preset cookie, got %v", cookies)
	}
	if got := w.Header().Values("Set-Cookie"); len(got) != 1 {
		t.Errorf("Set-Cookie headers = %v, want only the preset one", got)
	}
	if got := w.Header().Get("X-Preset"); got != "keep-me" {
		t.Errorf("preset header changed: %q", got)
	}
}

// TestFeatureAtomicSaveInvalidCookie covers the other two preparation
// failures called out by the feature: an invalid cookie name and invalid
// cookie options. Neither may reach the ResponseWriter.
func TestFeatureAtomicSaveInvalidCookie(t *testing.T) {
	store := NewCookieStore(featureTestKey)

	t.Run("invalid name", func(t *testing.T) {
		r, w := newFeatureRequest(t)
		reg := GetRegistry(r)
		// CookieStore.New does not validate the name; Registry.Get would,
		// so insert the malformed session directly.
		bad, err := store.New(r, "bad name")
		if err != nil {
			t.Fatalf("New: %v", err)
		}
		reg.sessions["bad name"] = sessionInfo{s: bad}

		if err := reg.AtomicSave(w); err == nil {
			t.Fatal("expected cookie name validation error")
		}
		if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "preset" {
			t.Fatalf("response must keep only the preset cookie, got %v", cookies)
		}
	})

	t.Run("invalid options", func(t *testing.T) {
		r, w := newFeatureRequest(t)
		bad, err := store.Get(r, "option-session")
		if err != nil {
			t.Fatalf("Get: %v", err)
		}
		bad.Values["ok"] = "yes"
		// Cookie.Valid rejects a Path containing a newline byte.
		bad.Options.Path = "/bad\npath"

		var atomicErr *AtomicSaveError
		if err := AtomicSave(r, w); !errors.As(err, &atomicErr) {
			t.Fatalf("expected *AtomicSaveError for invalid options, got %v", err)
		}
		if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "preset" {
			t.Fatalf("response must keep only the preset cookie, got %v", cookies)
		}
		if got := w.Header().Get("X-Preset"); got != "keep-me" {
			t.Errorf("preset header changed: %q", got)
		}
	})
}

// seedFlashSession performs the first request: it stores one flash in each
// of two flash groups, saves atomically, and returns a follow-up request
// carrying the resulting cookie.
func seedFlashSession(t *testing.T, store *CookieStore, name string) *http.Request {
	t.Helper()
	r := httptest.NewRequest(http.MethodGet, "/", nil)
	s, err := store.Get(r, name)
	if err != nil {
		t.Fatalf("seed Get: %v", err)
	}
	s.AddFlash("old-default")
	s.AddFlash("old-alert", "alerts")
	w := httptest.NewRecorder()
	if err := AtomicSave(r, w); err != nil {
		t.Fatalf("seed AtomicSave: %v", err)
	}
	r2 := httptest.NewRequest(http.MethodGet, "/", nil)
	for _, c := range w.Result().Cookies() {
		r2.AddCookie(c)
	}
	return r2
}

// TestFeatureFlashViewRetryAfterFailure drives the headline flash flow:
// read the batch, append a new flash, fail the atomic save, retry within the
// same request and still see the original batch, then save successfully and
// confirm the old flashes vanished while the appended one survives.
func TestFeatureFlashViewRetryAfterFailure(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	const name = "flash-session"
	r := seedFlashSession(t, store, name)

	s, err := store.Get(r, name)
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	view := s.FlashView()
	if got := view.Flashes(); len(got) != 1 || got[0] != "old-default" {
		t.Fatalf("first view = %v, want [old-default]", got)
	}
	// Repeated views must not dequeue the same flashes a second time.
	if again := s.FlashView(); again != view {
		t.Fatal("FlashView returned a different view on repeat")
	} else if got := again.Flashes(); len(got) != 1 {
		t.Fatalf("repeat view dequeued again: %v", got)
	}

	// Anything appended after the view was taken belongs to the next batch.
	s.AddFlash("new-default")

	// Force a preparation failure and confirm nothing is written.
	s.Values["boom"] = make(chan int)
	w1 := httptest.NewRecorder()
	w1.Header().Set("X-Preset", "keep-me")
	if err := AtomicSave(r, w1); err == nil {
		t.Fatal("expected encoding failure on first attempt")
	}
	if cookies := w1.Result().Cookies(); len(cookies) != 0 {
		t.Fatalf("failed attempt wrote cookies: %v", cookies)
	}
	if got := w1.Header().Get("X-Preset"); got != "keep-me" {
		t.Errorf("preset header changed: %q", got)
	}

	// Retry the same request with a fresh recorder: the dequeued batch must
	// still be readable through the same view.
	if got := s.FlashView().Flashes(); len(got) != 1 || got[0] != "old-default" {
		t.Fatalf("retry lost the original flash batch: %v", got)
	}
	delete(s.Values, "boom")
	w2 := httptest.NewRecorder()
	if err := AtomicSave(r, w2); err != nil {
		t.Fatalf("retry AtomicSave: %v", err)
	}
	if cookies := w2.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != name {
		t.Fatalf("retry should commit exactly one session cookie, got %v", cookies)
	}

	// A brand-new request sees the old batch gone and the appended flash.
	r3 := httptest.NewRequest(http.MethodGet, "/", nil)
	r3.AddCookie(w2.Result().Cookies()[0])
	s3, err := store.Get(r3, name)
	if err != nil {
		t.Fatalf("reload: %v", err)
	}
	if got := s3.Flashes(); len(got) != 1 || got[0] != "new-default" {
		t.Errorf("next request default flashes = %v, want [new-default]", got)
	}
}

// TestFeatureFlashViewMultipleGroups checks that flash groups under
// different keys get independent views, each dequeued once, and that
// post-read appends in every group survive the save.
func TestFeatureFlashViewMultipleGroups(t *testing.T) {
	store := NewCookieStore(featureTestKey)
	const name = "group-session"
	r := seedFlashSession(t, store, name)

	s, err := store.Get(r, name)
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	def := s.FlashView()
	alerts := s.FlashView("alerts")
	if got := def.Flashes(); len(got) != 1 || got[0] != "old-default" {
		t.Errorf("default view = %v, want [old-default]", got)
	}
	if got := alerts.Flashes(); len(got) != 1 || got[0] != "old-alert" {
		t.Errorf("alerts view = %v, want [old-alert]", got)
	}
	if s.FlashView() != def || s.FlashView("alerts") != alerts {
		t.Error("repeated FlashView calls must return the same view per key")
	}

	s.AddFlash("new-default")
	s.AddFlash("new-alert", "alerts")

	w := httptest.NewRecorder()
	if err := AtomicSave(r, w); err != nil {
		t.Fatalf("AtomicSave: %v", err)
	}

	r2 := httptest.NewRequest(http.MethodGet, "/", nil)
	r2.AddCookie(w.Result().Cookies()[0])
	s2, err := store.Get(r2, name)
	if err != nil {
		t.Fatalf("reload: %v", err)
	}
	if got := s2.Flashes(); len(got) != 1 || got[0] != "new-default" {
		t.Errorf("next request default flashes = %v, want [new-default]", got)
	}
	if got := s2.Flashes("alerts"); len(got) != 1 || got[0] != "new-alert" {
		t.Errorf("next request alert flashes = %v, want [new-alert]", got)
	}
}

// countingStore is a custom Store without PreparableStore support, used to
// prove the atomic entry point rejects it before touching any store method.
type countingStore struct {
	newCalls  int
	saveCalls int
}

func (c *countingStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(c, name)
}

func (c *countingStore) New(r *http.Request, name string) (*Session, error) {
	c.newCalls++
	s := NewSession(c, name)
	s.IsNew = true
	return s, nil
}

func (c *countingStore) Save(r *http.Request, w http.ResponseWriter, s *Session) error {
	c.saveCalls++
	http.SetCookie(w, NewCookie(s.Name(), "custom-value", s.Options))
	return nil
}

// TestFeatureUnsupportedStoreZeroCalls verifies that a store which cannot
// promise side-effect-free preparation is rejected explicitly, with zero
// Store calls and an untouched response, while the classic Save path keeps
// working with it.
func TestFeatureUnsupportedStoreZeroCalls(t *testing.T) {
	custom := &countingStore{}
	if _, ok := interface{}(custom).(PreparableStore); ok {
		t.Fatal("countingStore must not implement PreparableStore")
	}
	if _, ok := interface{}(NewFilesystemStore(t.TempDir())).(PreparableStore); ok {
		t.Fatal("FilesystemStore must not opt into atomic preparation")
	}

	r, w := newFeatureRequest(t)
	reg := GetRegistry(r)
	s, err := custom.New(r, "custom-session")
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	reg.sessions["custom-session"] = sessionInfo{s: s}

	err = reg.AtomicSave(w)
	if err == nil {
		t.Fatal("expected explicit rejection of an unpreparable store")
	}
	var atomicErr *AtomicSaveError
	if !errors.As(err, &atomicErr) {
		t.Fatalf("error %v is not *AtomicSaveError", err)
	}
	if atomicErr.SessionName != "custom-session" {
		t.Errorf("SessionName = %q, want custom-session", atomicErr.SessionName)
	}
	if custom.saveCalls != 0 {
		t.Errorf("Save called %d times, want 0", custom.saveCalls)
	}
	if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "preset" {
		t.Fatalf("response must keep only the preset cookie, got %v", cookies)
	}
	if got := w.Header().Get("X-Preset"); got != "keep-me" {
		t.Errorf("preset header changed: %q", got)
	}

	// The non-atomic interfaces remain compatible with the custom store.
	w2 := httptest.NewRecorder()
	if err := reg.Save(w2); err != nil {
		t.Fatalf("Registry.Save: %v", err)
	}
	if custom.saveCalls != 1 {
		t.Errorf("classic Save called %d times, want 1", custom.saveCalls)
	}
	if cookies := w2.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "custom-session" {
		t.Fatalf("classic Save cookie mismatch: %v", cookies)
	}
}

// TestFeatureMixedStoresRejectedBeforeAnyWrite mixes a preparable
// CookieStore session with an unpreparable custom store in one request. The
// whole batch must be refused before any cookie is committed and before the
// custom store's Save runs, even though one of the sessions was perfectly
// savable on its own.
func TestFeatureMixedStoresRejectedBeforeAnyWrite(t *testing.T) {
	cookieStore := NewCookieStore(featureTestKey)
	custom := &countingStore{}

	r, w := newFeatureRequest(t)
	if _, err := cookieStore.Get(r, "cookie-session"); err != nil {
		t.Fatalf("cookie Get: %v", err)
	}
	customSession, err := custom.New(r, "custom-session")
	if err != nil {
		t.Fatalf("custom New: %v", err)
	}
	GetRegistry(r).sessions["custom-session"] = sessionInfo{s: customSession}

	if err := AtomicSave(r, w); err == nil {
		t.Fatal("expected rejection of the mixed-store batch")
	}
	if custom.saveCalls != 0 {
		t.Errorf("custom Save called %d times, want 0", custom.saveCalls)
	}
	if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "preset" {
		t.Fatalf("no session cookie may be committed, got %v", cookies)
	}
}

// TestFeatureClassicInterfacesPreserved guards the legacy behavior:
// Session.Save, Registry.Save and package-level Save still write through
// immediately, without requiring PreparableStore, and classic flash
// dequeue semantics are unchanged.
func TestFeatureClassicInterfacesPreserved(t *testing.T) {
	store := NewCookieStore(featureTestKey)

	t.Run("Session.Save", func(t *testing.T) {
		r := httptest.NewRequest(http.MethodGet, "/", nil)
		s, err := store.Get(r, "legacy-session")
		if err != nil {
			t.Fatalf("Get: %v", err)
		}
		s.Values["k"] = "v"
		w := httptest.NewRecorder()
		if err := s.Save(r, w); err != nil {
			t.Fatalf("Session.Save: %v", err)
		}
		if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "legacy-session" {
			t.Fatalf("Session.Save cookies = %v", cookies)
		}
	})

	t.Run("package Save over two sessions", func(t *testing.T) {
		r := httptest.NewRequest(http.MethodGet, "/", nil)
		a, _ := store.Get(r, "legacy-a")
		b, _ := store.Get(r, "legacy-b")
		a.Values["x"] = 1
		b.Values["y"] = 2
		w := httptest.NewRecorder()
		if err := Save(r, w); err != nil {
			t.Fatalf("Save: %v", err)
		}
		names := setCookieNames(w.Result().Cookies())
		if !names["legacy-a"] || !names["legacy-b"] {
			t.Fatalf("missing legacy cookies in %v", names)
		}
	})

	t.Run("classic flash dequeue", func(t *testing.T) {
		r := httptest.NewRequest(http.MethodGet, "/", nil)
		s, _ := store.Get(r, "legacy-flash")
		s.AddFlash("one")
		s.AddFlash("two", "alerts")
		if got := s.Flashes(); len(got) != 1 || got[0] != "one" {
			t.Errorf("Flashes = %v, want [one]", got)
		}
		if got := s.Flashes(); got != nil {
			t.Errorf("second Flashes = %v, want nil", got)
		}
		if got := s.Flashes("alerts"); len(got) != 1 || got[0] != "two" {
			t.Errorf("Flashes(alerts) = %v, want [two]", got)
		}
	})

	t.Run("empty atomic save", func(t *testing.T) {
		r, w := newFeatureRequest(t)
		if err := AtomicSave(r, w); err != nil {
			t.Fatalf("AtomicSave with no sessions: %v", err)
		}
		if cookies := w.Result().Cookies(); len(cookies) != 1 || cookies[0].Name != "preset" {
			t.Fatalf("empty batch must write nothing, got %v", cookies)
		}
	})
}
