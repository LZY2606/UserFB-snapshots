// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"net/http"
	"net/http/httptest"
	"reflect"
	"strings"
	"testing"
)

var testKey = []byte("01234567890123456789012345678901")

// requestWithCookies builds a follow-up request carrying the cookies set on
// a previous response.
func requestWithCookies(cookies []*http.Cookie) *http.Request {
	r := httptest.NewRequest("GET", "/", nil)
	for _, c := range cookies {
		r.AddCookie(c)
	}
	return r
}

// cookieNames returns the names of all cookies set on the recorder.
func cookieNames(w *httptest.ResponseRecorder) []string {
	var names []string
	for _, c := range w.Result().Cookies() {
		names = append(names, c.Name)
	}
	return names
}

// TestFeatureAtomicSaveTwoSessions checks that SaveAll writes one cookie per
// registered session and leaves pre-existing response headers untouched.
func TestFeatureAtomicSaveTwoSessions(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)

	s1, err := store.Get(r, "one")
	if err != nil {
		t.Fatal(err)
	}
	s1.Values["user"] = "alice"
	s2, err := store.Get(r, "two")
	if err != nil {
		t.Fatal(err)
	}
	s2.Values["cart"] = "books"

	w := httptest.NewRecorder()
	w.Header().Set("X-Preset", "keep")
	if err := SaveAll(r, w); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}
	if got := w.Header().Get("X-Preset"); got != "keep" {
		t.Fatalf("pre-existing header changed: %q", got)
	}
	cookies := w.Result().Cookies()
	if len(cookies) != 2 {
		t.Fatalf("expected 2 cookies, got %d: %v", len(cookies), cookieNames(w))
	}

	// Both sessions must round-trip through the cookies that were written.
	r2 := requestWithCookies(cookies)
	g1, err := store.New(r2, "one")
	if err != nil {
		t.Fatal(err)
	}
	if g1.IsNew || g1.Values["user"] != "alice" {
		t.Fatalf("session one not persisted: %+v", g1.Values)
	}
	g2, err := store.New(r2, "two")
	if err != nil {
		t.Fatal(err)
	}
	if g2.IsNew || g2.Values["cart"] != "books" {
		t.Fatalf("session two not persisted: %+v", g2.Values)
	}
}

// TestFeatureAtomicSaveEncodingFailure checks that when one session out of a
// batch cannot be encoded, no Set-Cookie header is written at all and the
// pre-existing response headers are preserved.
func TestFeatureAtomicSaveEncodingFailure(t *testing.T) {
	store := NewCookieStore(testKey)
	r := httptest.NewRequest("GET", "/", nil)

	good, err := store.Get(r, "good")
	if err != nil {
		t.Fatal(err)
	}
	good.Values["user"] = "alice"
	bad, err := store.Get(r, "bad")
	if err != nil {
		t.Fatal(err)
	}
	bad.Values["broken"] = make(chan int) // cannot be gob-encoded

	w := httptest.NewRecorder()
	w.Header().Set("X-Preset", "keep")
	w.Header().Add("Set-Cookie", "preset=1")

	if err := SaveAll(r, w); err == nil {
		t.Fatal("expected SaveAll to fail")
	}
	if got := w.Header().Get("X-Preset"); got != "keep" {
		t.Fatalf("pre-existing header changed: %q", got)
	}
	setCookies := w.Header().Values("Set-Cookie")
	if len(setCookies) != 1 || setCookies[0] != "preset=1" {
		t.Fatalf("expected only the pre-existing Set-Cookie, got %v", setCookies)
	}
}

// TestFeatureAtomicSaveInvalidCookie checks that an invalid cookie name or
// invalid options are reported during the prepare phase, before anything is
// written to the response.
func TestFeatureAtomicSaveInvalidCookie(t *testing.T) {
	store := NewCookieStore(testKey)

	// Invalid options (control character in Path) via SaveAll.
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "opts")
	if err != nil {
		t.Fatal(err)
	}
	s.Values["user"] = "alice"
	s.Options.Path = "bad\npath"

	w := httptest.NewRecorder()
	w.Header().Set("X-Preset", "keep")
	if err := SaveAll(r, w); err == nil {
		t.Fatal("expected SaveAll to fail for invalid options")
	}
	if got := w.Header().Get("X-Preset"); got != "keep" {
		t.Fatalf("pre-existing header changed: %q", got)
	}
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}

	// Invalid cookie name rejected by the prepare phase directly.
	sess := NewSession(store, "bad name")
	sess.Values["user"] = "alice"
	if _, err := store.Prepare(r, sess); err == nil {
		t.Fatal("expected Prepare to fail for invalid cookie name")
	}
}

// TestFeatureFlashViewRetryAfterFailure checks the confirmable flash view:
// the batch survives a failed atomic save within the same request, is dropped
// once the save commits, and flashes appended after the view are kept for
// the next request.
func TestFeatureFlashViewRetryAfterFailure(t *testing.T) {
	store := NewCookieStore(testKey)

	// Request 1: seed two flashes.
	r1 := httptest.NewRequest("GET", "/", nil)
	s1, err := store.Get(r1, "sess")
	if err != nil {
		t.Fatal(err)
	}
	s1.AddFlash("old-1")
	s1.AddFlash("old-2")
	w1 := httptest.NewRecorder()
	if err := SaveAll(r1, w1); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}

	// Request 2: view the batch, append a new flash, fail the save, retry.
	r2 := requestWithCookies(w1.Result().Cookies())
	s2, err := store.Get(r2, "sess")
	if err != nil {
		t.Fatal(err)
	}
	want := []interface{}{"old-1", "old-2"}
	if got := s2.ViewFlashes(); !reflect.DeepEqual(got, want) {
		t.Fatalf("ViewFlashes = %v, want %v", got, want)
	}
	// Taking the view again must not dequeue the batch twice.
	if got := s2.ViewFlashes(); !reflect.DeepEqual(got, want) {
		t.Fatalf("second ViewFlashes = %v, want %v", got, want)
	}
	s2.AddFlash("new-1")

	s2.Values["broken"] = make(chan int)
	w2 := httptest.NewRecorder()
	if err := SaveAll(r2, w2); err == nil {
		t.Fatal("expected SaveAll to fail")
	}
	if got := w2.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
	// After the failed save the same batch is still readable for a retry.
	if got := s2.ViewFlashes(); !reflect.DeepEqual(got, want) {
		t.Fatalf("ViewFlashes after failed save = %v, want %v", got, want)
	}

	delete(s2.Values, "broken")
	w3 := httptest.NewRecorder()
	if err := SaveAll(r2, w3); err != nil {
		t.Fatalf("SaveAll retry failed: %v", err)
	}
	if got := cookieNames(w3); len(got) != 1 || got[0] != "sess" {
		t.Fatalf("expected one cookie for sess, got %v", got)
	}

	// Request 3: the viewed batch is gone, the flash appended after the
	// view was kept for this request.
	r3 := requestWithCookies(w3.Result().Cookies())
	s3, err := store.Get(r3, "sess")
	if err != nil {
		t.Fatal(err)
	}
	if got, want := s3.Flashes(), []interface{}{"new-1"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("Flashes = %v, want %v", got, want)
	}
}

// TestFeatureFlashViewMultipleGroups checks that flash views work
// independently per flash key: viewed groups are confirmed on save, new
// additions to a viewed group are kept, and unviewed groups are untouched.
func TestFeatureFlashViewMultipleGroups(t *testing.T) {
	store := NewCookieStore(testKey)

	// Request 1: seed three flash groups.
	r1 := httptest.NewRequest("GET", "/", nil)
	s1, err := store.Get(r1, "sess")
	if err != nil {
		t.Fatal(err)
	}
	s1.AddFlash("d1") // default "_flash" group
	s1.AddFlash("a1", "group-a")
	s1.AddFlash("b1", "group-b")
	w1 := httptest.NewRecorder()
	if err := SaveAll(r1, w1); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}

	// Request 2: view two of the three groups, append to one of them.
	r2 := requestWithCookies(w1.Result().Cookies())
	s2, err := store.Get(r2, "sess")
	if err != nil {
		t.Fatal(err)
	}
	if got, want := s2.ViewFlashes(), []interface{}{"d1"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("ViewFlashes() = %v, want %v", got, want)
	}
	if got, want := s2.ViewFlashes("group-a"), []interface{}{"a1"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("ViewFlashes(group-a) = %v, want %v", got, want)
	}
	s2.AddFlash("a2", "group-a")
	w2 := httptest.NewRecorder()
	if err := SaveAll(r2, w2); err != nil {
		t.Fatalf("SaveAll failed: %v", err)
	}

	// Request 3: viewed groups dropped (except the new addition), the
	// unviewed group is still there.
	r3 := requestWithCookies(w2.Result().Cookies())
	s3, err := store.Get(r3, "sess")
	if err != nil {
		t.Fatal(err)
	}
	if got := s3.Flashes(); len(got) != 0 {
		t.Fatalf("default group flashes = %v, want none", got)
	}
	if got, want := s3.Flashes("group-a"), []interface{}{"a2"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("group-a flashes = %v, want %v", got, want)
	}
	if got, want := s3.Flashes("group-b"), []interface{}{"b1"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("group-b flashes = %v, want %v", got, want)
	}
}

// countingStore is a Store that does not implement Preparer and counts how
// often its methods are called.
type countingStore struct {
	saves int
}

func (c *countingStore) Get(r *http.Request, name string) (*Session, error) {
	return GetRegistry(r).Get(c, name)
}

func (c *countingStore) New(r *http.Request, name string) (*Session, error) {
	return NewSession(c, name), nil
}

func (c *countingStore) Save(r *http.Request, w http.ResponseWriter, s *Session) error {
	c.saves++
	return nil
}

// TestFeatureAtomicSaveUnsupportedStore checks that SaveAll fails with a
// clear error before calling any store method when a registered store does
// not support the side-effect-free prepare phase.
func TestFeatureAtomicSaveUnsupportedStore(t *testing.T) {
	r := httptest.NewRequest("GET", "/", nil)

	cs := &countingStore{}
	s1, err := cs.Get(r, "custom")
	if err != nil {
		t.Fatal(err)
	}
	s1.Values["k"] = "v"

	fs := NewFilesystemStore(t.TempDir(), testKey)
	s2, err := fs.Get(r, "files")
	if err != nil {
		t.Fatal(err)
	}
	s2.Values["k"] = "v"

	w := httptest.NewRecorder()
	err = SaveAll(r, w)
	if err == nil {
		t.Fatal("expected SaveAll to fail for stores without prepare support")
	}
	if !strings.Contains(err.Error(), "does not support atomic save") {
		t.Fatalf("unexpected error: %v", err)
	}
	if cs.saves != 0 {
		t.Fatalf("store Save called %d times, want 0", cs.saves)
	}
	if got := w.Header().Values("Set-Cookie"); len(got) != 0 {
		t.Fatalf("expected no Set-Cookie headers, got %v", got)
	}
}

// TestFeatureLegacySaveCompat checks that the pre-existing save entry points
// keep their behavior when the atomic entry point is not used.
func TestFeatureLegacySaveCompat(t *testing.T) {
	store := NewCookieStore(testKey)

	// Session.Save writes immediately and reports encoding errors.
	r := httptest.NewRequest("GET", "/", nil)
	s, err := store.Get(r, "solo")
	if err != nil {
		t.Fatal(err)
	}
	s.Values["user"] = "alice"
	w := httptest.NewRecorder()
	if err := s.Save(r, w); err != nil {
		t.Fatalf("Session.Save failed: %v", err)
	}
	if got := cookieNames(w); len(got) != 1 || got[0] != "solo" {
		t.Fatalf("expected one cookie for solo, got %v", got)
	}
	s.Values["broken"] = make(chan int)
	if err := s.Save(r, httptest.NewRecorder()); err == nil {
		t.Fatal("expected Session.Save to fail for unencodable value")
	}
	delete(s.Values, "broken")

	// Flashes keeps its destructive read semantics.
	s.AddFlash("flash-1")
	if got := s.Flashes(); len(got) != 1 || got[0] != "flash-1" {
		t.Fatalf("Flashes = %v, want [flash-1]", got)
	}
	if got := s.Flashes(); len(got) != 0 {
		t.Fatalf("Flashes after read = %v, want none", got)
	}

	// Registry.Save saves each session independently: the good session's
	// cookie is written even though another session fails (non-atomic).
	r2 := httptest.NewRequest("GET", "/", nil)
	good, err := store.Get(r2, "good")
	if err != nil {
		t.Fatal(err)
	}
	good.Values["user"] = "bob"
	bad, err := store.Get(r2, "bad")
	if err != nil {
		t.Fatal(err)
	}
	bad.Values["broken"] = make(chan int)
	w2 := httptest.NewRecorder()
	err = GetRegistry(r2).Save(w2)
	if err == nil {
		t.Fatal("expected Registry.Save to report the failing session")
	}
	if _, ok := err.(MultiError); !ok {
		t.Fatalf("expected MultiError, got %T", err)
	}
	if got := cookieNames(w2); len(got) != 1 || got[0] != "good" {
		t.Fatalf("expected only the good session cookie, got %v", got)
	}
}
