// Copyright 2026 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"net/http"
	"net/http/httptest"
	"testing"
)

// legacyTestKey is a fixed 32-byte authentication key for the legacy
// interface regression tests.
var legacyTestKey = []byte("01234567890123456789012345678901")

func legacyRequestWithCookie(c *http.Cookie) *http.Request {
	r := httptest.NewRequest("GET", "/", nil)
	r.AddCookie(c)
	return r
}

// legacyFakeStore is a minimal Store implementation that counts Save calls,
// used to prove the old Registry.Save path still drives custom stores.
type legacyFakeStore struct {
	saveCalls int
}

func (f *legacyFakeStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(f, name)
}

func (f *legacyFakeStore) New(r *http.Request, name string) (*Session, error) {
	session := NewSession(f, name)
	session.Options = &Options{Path: "/", MaxAge: 3600}
	session.IsNew = true
	return session, nil
}

func (f *legacyFakeStore) Save(r *http.Request, w http.ResponseWriter, s *Session) error {
	f.saveCalls++
	http.SetCookie(w, NewCookie(s.Name(), "legacy-fake-value", s.Options))
	return nil
}

// TestLegacySessionSaveFlashesAndRetry covers the original Session.Save
// entry point and the original Flash semantics (read deletes the group).
func TestLegacySessionSaveFlashesAndRetry(t *testing.T) {
	store := NewCookieStore(legacyTestKey)
	r := httptest.NewRequest("GET", "/", nil)

	session, err := store.Get(r, "legacy-session")
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	session.Values["user"] = "alice"
	session.AddFlash("first")
	session.AddFlash("second")

	w := httptest.NewRecorder()
	if err := session.Save(r, w); err != nil {
		t.Fatalf("Session.Save: %v", err)
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 1 {
		t.Fatalf("want exactly 1 Set-Cookie, got %d", len(cookies))
	}
	if cookies[0].Name != "legacy-session" {
		t.Fatalf("unexpected cookie name %q", cookies[0].Name)
	}

	// Next request: the cookie carries the values and the flashes.
	r2 := legacyRequestWithCookie(cookies[0])
	restored, err := store.Get(r2, "legacy-session")
	if err != nil {
		t.Fatalf("restore Get: %v", err)
	}
	flashes := restored.Flashes()
	if len(flashes) != 2 || flashes[0] != "first" || flashes[1] != "second" {
		t.Fatalf("unexpected flashes: %#v", flashes)
	}
	if again := restored.Flashes(); len(again) != 0 {
		t.Fatalf("legacy Flashes must dequeue once, second read got %#v", again)
	}
	if restored.Values["user"] != "alice" {
		t.Fatalf("regular value not restored: %#v", restored.Values["user"])
	}

	// Saving after the legacy read persists the dequeue.
	w2 := httptest.NewRecorder()
	if err := restored.Save(r2, w2); err != nil {
		t.Fatalf("re-save: %v", err)
	}
	if len(w2.Result().Cookies()) != 1 {
		t.Fatalf("want 1 cookie on re-save, got %d", len(w2.Result().Cookies()))
	}
	r3 := legacyRequestWithCookie(w2.Result().Cookies()[0])
	after, err := store.New(r3, "legacy-session")
	if err != nil {
		t.Fatalf("decode after re-save: %v", err)
	}
	if got := after.Flashes(); len(got) != 0 {
		t.Fatalf("flashes should be gone after legacy save, got %#v", got)
	}
}

// TestLegacySessionSaveEncodeError proves the old Save still reports gob
// encoding failures and writes no cookie for the failing session.
func TestLegacySessionSaveEncodeError(t *testing.T) {
	store := NewCookieStore(legacyTestKey)
	r := httptest.NewRequest("GET", "/", nil)
	session, err := store.Get(r, "bad-legacy")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["boom"] = make(chan int)

	w := httptest.NewRecorder()
	if err := session.Save(r, w); err == nil {
		t.Fatal("expected encoding error for chan value")
	}
	if len(w.Header().Values("Set-Cookie")) != 0 {
		t.Fatalf("no Set-Cookie may be written on encode failure: %v",
			w.Header().Values("Set-Cookie"))
	}
}

// TestLegacyRegistrySaveAndCustomStore covers Registry.Save and the
// package-level Save with a mix of CookieStore and a custom Store.
func TestLegacyRegistrySaveAndCustomStore(t *testing.T) {
	cookieStore := NewCookieStore(legacyTestKey)
	custom := &legacyFakeStore{}

	r := httptest.NewRequest("GET", "/", nil)

	cookieSession, err := cookieStore.Get(r, "cookie-one")
	if err != nil {
		t.Fatal(err)
	}
	cookieSession.Values["kind"] = "cookie"

	customSession, err := custom.Get(r, "custom-one")
	if err != nil {
		t.Fatal(err)
	}
	customSession.Values["kind"] = "custom"

	w := httptest.NewRecorder()
	if err := GetRegistry(r).Save(w); err != nil {
		t.Fatalf("Registry.Save: %v", err)
	}
	if custom.saveCalls != 1 {
		t.Fatalf("custom Store.Save calls = %d, want 1", custom.saveCalls)
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 2 {
		t.Fatalf("want 2 cookies from Registry.Save, got %d (%v)",
			len(cookies), w.Header().Values("Set-Cookie"))
	}
	names := map[string]bool{}
	for _, c := range cookies {
		names[c.Name] = true
	}
	if !names["cookie-one"] || !names["custom-one"] {
		t.Fatalf("missing session cookies: %v", names)
	}

	// Package-level Save uses the same request registry and keeps working.
	w2 := httptest.NewRecorder()
	if err := Save(r, w2); err != nil {
		t.Fatalf("package Save: %v", err)
	}
	if len(w2.Result().Cookies()) != 2 {
		t.Fatalf("package Save produced %d cookies", len(w2.Result().Cookies()))
	}
	if custom.saveCalls != 2 {
		t.Fatalf("custom Store.Save calls = %d after package Save, want 2",
			custom.saveCalls)
	}
}

// TestLegacyCookieStoreDefaults checks the stock CookieStore options and
// cookie attributes survive a save round trip.
func TestLegacyCookieStoreDefaults(t *testing.T) {
	store := NewCookieStore(legacyTestKey)
	r := httptest.NewRequest("GET", "/", nil)
	session, err := store.Get(r, "attrs")
	if err != nil {
		t.Fatal(err)
	}
	session.Values["ok"] = true

	w := httptest.NewRecorder()
	if err := session.Save(r, w); err != nil {
		t.Fatal(err)
	}
	cookie := w.Result().Cookies()[0]
	if cookie.Path != "/" {
		t.Errorf("default Path = %q, want /", cookie.Path)
	}
	if !cookie.Secure {
		t.Error("default CookieStore options set Secure=true")
	}
	if cookie.MaxAge != store.Options.MaxAge {
		t.Errorf("MaxAge = %d, want %d", cookie.MaxAge, store.Options.MaxAge)
	}
}
