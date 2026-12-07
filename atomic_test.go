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

// newPresetRecorder returns a recorder with a pre-existing response header,
// so tests can prove failed atomic saves leave the response untouched.
func newPresetRecorder() *httptest.ResponseRecorder {
	w := httptest.NewRecorder()
	w.Header().Set("X-Existing", "keep")
	return w
}

func checkPresetHeader(t *testing.T, w *httptest.ResponseRecorder) {
	t.Helper()
	if got := w.Header().Get("X-Existing"); got != "keep" {
		t.Fatalf("pre-existing header changed: %q", got)
	}
}

// decodeSessionValues round-trips a saved cookie back into session values.
func decodeSessionValues(t *testing.T, store *CookieStore, name string,
	cookie *http.Cookie) map[interface{}]interface{} {
	t.Helper()
	r := httptest.NewRequest("GET", "/", nil)
	r.AddCookie(cookie)
	s, err := store.New(r, name)
	if err != nil {
		t.Fatalf("decoding saved cookie failed: %v", err)
	}
	return s.Values
}

func findCookie(cookies []*http.Cookie, name string) *http.Cookie {
	for _, c := range cookies {
		if c.Name == name {
			return c
		}
	}
	return nil
}

// TestFeatureAtomicSaveTwoSessions covers the happy path: two valid
// CookieStore sessions are saved with a single atomic call.
func TestFeatureAtomicSaveTwoSessions(t *testing.T) {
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

	w := newPresetRecorder()
	if err := SaveAll(r, w, a, b); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}
	checkPresetHeader(t, w)
	cookies := w.Result().Cookies()
	if len(cookies) != 2 {
		t.Fatalf("expected two Set-Cookie headers, got %v", cookies)
	}
	if got := decodeSessionValues(t, store, "a", findCookie(cookies, "a")); got["x"] != "1" {
		t.Fatalf("session a lost its value: %v", got)
	}
	if got := decodeSessionValues(t, store, "b", findCookie(cookies, "b")); got["y"] != "2" {
		t.Fatalf("session b lost its value: %v", got)
	}
}

// TestFeatureAtomicSaveOneBadEncoding saves one good and one broken session:
// nothing may be written, not even the cookie for the good session.
func TestFeatureAtomicSaveOneBadEncoding(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)
	good, err := store.Get(r, "good")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	bad, err := store.Get(r, "bad")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	good.Values["x"] = "1"
	bad.Values["oops"] = make(chan int) // not gob-encodable

	w := newPresetRecorder()
	if err := SaveAll(r, w, good, bad); err == nil {
		t.Fatal("expected encoding error")
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
}

// TestFeatureAtomicSaveInvalidNameAndOptions rejects invalid cookie names and
// invalid options before anything is written.
func TestFeatureAtomicSaveInvalidNameAndOptions(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)

	badName, err := store.New(r, "bad name")
	if err != nil {
		t.Fatalf("New failed: %v", err)
	}
	w := newPresetRecorder()
	if err := SaveAll(r, w, badName); err == nil ||
		!strings.Contains(err.Error(), "invalid character in cookie name") {
		t.Fatalf("expected invalid cookie name error, got %v", err)
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}

	badPath, err := store.Get(r, "path")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	badPath.Options.Path = "/bad\npath"
	w = newPresetRecorder()
	if err := SaveAll(r, w, badPath); err == nil ||
		!strings.Contains(err.Error(), "invalid character in cookie path") {
		t.Fatalf("expected invalid cookie path error, got %v", err)
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
}

// TestFeatureAtomicSaveFlashViewRetry reads a flash batch through a view,
// appends a new flash, fails the save, retries, and checks that only the
// viewed batch is dequeued.
func TestFeatureAtomicSaveFlashViewRetry(t *testing.T) {
	store := NewCookieStore(testKey)

	// Seed a session carrying one flash.
	r1 := httptest.NewRequest("GET", "/", nil)
	seed, err := store.Get(r1, "s")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	seed.AddFlash("m1")
	seedCookies := saveAndCookies(t, r1, seed)

	// Next request: view the flash batch, then decide what to save.
	r2 := httptest.NewRequest("GET", "/", nil)
	r2.AddCookie(seedCookies[0])
	s, err := store.Get(r2, "s")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	batch := s.ViewFlashes()
	if len(batch) != 1 || batch[0] != "m1" {
		t.Fatalf("expected flash batch [m1], got %v", batch)
	}
	// A second view of the same session must not dequeue again.
	if again := s.ViewFlashes(); len(again) != 1 || again[0] != "m1" {
		t.Fatalf("expected the same batch on repeated view, got %v", again)
	}
	// Flashes added after the view belong to the next request.
	s.AddFlash("m2")

	// First save attempt fails during encoding.
	s.Values["broken"] = make(chan int)
	w := newPresetRecorder()
	if err := SaveAll(r2, w, s); err == nil {
		t.Fatal("expected encoding error")
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
	// The failed save must not consume the batch: the same request can
	// still read it.
	if batch := s.ViewFlashes(); len(batch) != 1 || batch[0] != "m1" {
		t.Fatalf("expected original batch after failed save, got %v", batch)
	}
	if flashes, _ := s.Values[flashesKey].([]interface{}); len(flashes) != 2 {
		t.Fatalf("expected session values restored after failure, got %v", flashes)
	}

	// Retry without the broken value succeeds.
	delete(s.Values, "broken")
	w = newPresetRecorder()
	if err := SaveAll(r2, w, s); err != nil {
		t.Fatalf("SaveAll retry failed: %v", err)
	}
	checkPresetHeader(t, w)
	cookies := w.Result().Cookies()
	if len(cookies) != 1 {
		t.Fatalf("expected one Set-Cookie header, got %v", cookies)
	}
	// The viewed batch is gone from the saved cookie, but the flash added
	// after the view survives for the next request.
	values := decodeSessionValues(t, store, "s", cookies[0])
	flashes, _ := values[flashesKey].([]interface{})
	if len(flashes) != 1 || flashes[0] != "m2" {
		t.Fatalf("expected only the post-view flash to remain, got %v", flashes)
	}
}

// TestFeatureAtomicSaveFlashGroups checks that independent flash groups are
// dequeued independently by an atomic save.
func TestFeatureAtomicSaveFlashGroups(t *testing.T) {
	store := NewCookieStore(testKey)

	r1 := httptest.NewRequest("GET", "/", nil)
	seed, err := store.Get(r1, "s")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	seed.AddFlash("d1")           // default group
	seed.AddFlash("a1", "groupA") // group A
	seed.AddFlash("b1", "groupB") // group B
	seed.AddFlash("b2", "groupB") // group B
	seedCookies := saveAndCookies(t, r1, seed)

	r2 := httptest.NewRequest("GET", "/", nil)
	r2.AddCookie(seedCookies[0])
	s, err := store.Get(r2, "s")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	if got := s.ViewFlashes(); len(got) != 1 || got[0] != "d1" {
		t.Fatalf("expected default batch [d1], got %v", got)
	}
	if got := s.ViewFlashes("groupA"); len(got) != 1 || got[0] != "a1" {
		t.Fatalf("expected groupA batch [a1], got %v", got)
	}
	if got := s.ViewFlashes("groupB"); len(got) != 2 {
		t.Fatalf("expected groupB batch of 2, got %v", got)
	}
	// Repeated views return the same batches without dequeuing twice.
	if got := s.ViewFlashes("groupB"); len(got) != 2 {
		t.Fatalf("expected groupB batch of 2 again, got %v", got)
	}
	// New flashes appended after the views, in two different groups.
	s.AddFlash("a2", "groupA")
	s.AddFlash("d2")

	w := newPresetRecorder()
	if err := SaveAll(r2, w, s); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 1 {
		t.Fatalf("expected one Set-Cookie header, got %v", cookies)
	}
	values := decodeSessionValues(t, store, "s", cookies[0])
	if got, _ := values[flashesKey].([]interface{}); len(got) != 1 || got[0] != "d2" {
		t.Fatalf("expected default group to keep only [d2], got %v", got)
	}
	if got, _ := values["groupA"].([]interface{}); len(got) != 1 || got[0] != "a2" {
		t.Fatalf("expected groupA to keep only [a2], got %v", got)
	}
	if got, ok := values["groupB"]; ok {
		t.Fatalf("expected groupB to be fully dequeued, got %v", got)
	}
}

// countingStore is a Store that does not support atomic preparation and
// records every call made to it.
type countingStore struct {
	newCalls  int
	saveCalls int
}

func (s *countingStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(s, name)
}

func (s *countingStore) New(r *http.Request, name string) (*Session, error) {
	s.newCalls++
	return NewSession(s, name), nil
}

func (s *countingStore) Save(r *http.Request, w http.ResponseWriter,
	session *Session) error {
	s.saveCalls++
	return nil
}

// TestFeatureAtomicSaveUnsupportedStoreZeroCalls proves that a store without
// preparation support is rejected before any Store method is called.
func TestFeatureAtomicSaveUnsupportedStoreZeroCalls(t *testing.T) {
	unsupported := &countingStore{}
	cookieStore := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)

	good, err := cookieStore.Get(r, "good")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}
	good.Values["x"] = "1"
	custom, err := unsupported.Get(r, "custom")
	if err != nil {
		t.Fatalf("Get failed: %v", err)
	}

	w := newPresetRecorder()
	err = SaveAll(r, w, good, custom)
	if err == nil || !strings.Contains(err.Error(), "does not support atomic save") {
		t.Fatalf("expected unsupported store error, got %v", err)
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
	if unsupported.saveCalls != 0 {
		t.Fatalf("expected zero Save calls on unsupported store, got %d",
			unsupported.saveCalls)
	}
}

// TestFeatureRegistrySaveAtomic covers the registry-level atomic entry point.
func TestFeatureRegistrySaveAtomic(t *testing.T) {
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

	w := newPresetRecorder()
	if err := SaveAtomic(r, w); err != nil {
		t.Fatalf("SaveAtomic failed: %v", err)
	}
	checkPresetHeader(t, w)
	if got := w.Result().Cookies(); len(got) != 2 {
		t.Fatalf("expected two Set-Cookie headers, got %v", got)
	}

	// One broken session makes the whole registry save fail atomically.
	b.Values["oops"] = make(chan int)
	w = newPresetRecorder()
	if err := GetRegistry(r).SaveAtomic(w); err == nil {
		t.Fatal("expected encoding error")
	}
	checkPresetHeader(t, w)
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
}
