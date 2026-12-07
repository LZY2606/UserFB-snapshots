// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

var testKey = []byte("01234567890123456789012345678901")

// cookiesFor saves the session through the legacy path and returns the
// cookies recorded in the response.
func saveAndCookies(t *testing.T, r *http.Request, session *Session) []*http.Cookie {
	t.Helper()
	w := httptest.NewRecorder()
	if err := session.Save(r, w); err != nil {
		t.Fatalf("Save failed: %v", err)
	}
	return w.Result().Cookies()
}

func TestLegacyFlashes(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	s.AddFlash("notice")
	if flashes := s.Flashes(); len(flashes) != 1 || flashes[0] != "notice" {
		t.Fatalf("expected one flash, got %v", flashes)
	}
	if flashes := s.Flashes(); len(flashes) != 0 {
		t.Fatalf("expected flashes to be dequeued, got %v", flashes)
	}
}

func TestLegacySessionSave(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	s.Values["ok"] = "yes"
	cookies := saveAndCookies(t, r, s)
	if len(cookies) != 1 || cookies[0].Name != "a" {
		t.Fatalf("expected one cookie named a, got %v", cookies)
	}
}

func TestLegacySessionSaveEncodeError(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	s.Values["bad"] = make(chan int)
	w := httptest.NewRecorder()
	if err := s.Save(r, w); err == nil {
		t.Fatal("expected gob encoding error")
	}
	if got := w.Result().Cookies(); len(got) != 0 {
		t.Fatalf("expected no cookies on error, got %v", got)
	}
}

func TestLegacyRegistrySave(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	a, err := store.Get(r, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	b, err := store.Get(r, "b")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	a.Values["x"] = "1"
	b.Values["y"] = "2"
	w := httptest.NewRecorder()
	if err := Save(r, w); err != nil {
		t.Fatalf("Save failed: %v", err)
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 2 {
		t.Fatalf("expected two cookies, got %v", cookies)
	}
}

func TestLegacyCookieStoreRoundTrip(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	s.Values["user"] = "gorilla"
	cookies := saveAndCookies(t, r, s)

	r2 := httptest.NewRequest("GET", "/", nil)
	r2.AddCookie(cookies[0])
	s2, err := store.Get(r2, "a")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	if s2.IsNew {
		t.Fatal("expected existing session")
	}
	if s2.Values["user"] != "gorilla" {
		t.Fatalf("expected user=gorilla, got %v", s2.Values["user"])
	}
}

func TestLegacyFilesystemStore(t *testing.T) {
	store := NewFilesystemStore(t.TempDir(), testKey)
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "fs")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	s.Values["k"] = "v"
	cookies := saveAndCookies(t, r, s)
	if len(cookies) != 1 {
		t.Fatalf("expected one cookie, got %v", cookies)
	}

	r2 := httptest.NewRequest("GET", "/", nil)
	r2.AddCookie(cookies[0])
	s2, err := store.Get(r2, "fs")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	if s2.Values["k"] != "v" {
		t.Fatalf("expected k=v, got %v", s2.Values["k"])
	}
}

func TestLegacyInvalidCookieName(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	if _, err := store.Get(r, "bad name"); err == nil ||
		!strings.Contains(err.Error(), "invalid character in cookie name") {
		t.Fatalf("expected invalid cookie name error, got %v", err)
	}
}
