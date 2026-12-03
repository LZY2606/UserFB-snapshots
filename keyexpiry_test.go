package scs

import (
	"bytes"
	"context"
	"encoding/gob"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"reflect"
	"sort"
	"strings"
	"sync"
	"testing"
	"time"
)

// manualClock is a deterministic Clock whose time is controlled by the test.
type manualClock struct {
	mu  sync.Mutex
	now time.Time
}

func newManualClock(t time.Time) *manualClock {
	return &manualClock{now: t}
}

func (c *manualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *manualClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.now = c.now.Add(d)
	c.mu.Unlock()
}

// keyExpiryStore is a dependency-free Store (and IterableStore) that records
// commits/deletes and does not enforce session expiry itself, so tests can
// drive expiry purely through the replaceable Clock.
type keyExpiryCommitRecord struct {
	token  string
	b      []byte
	expiry time.Time
}

type keyExpiryStore struct {
	mu         sync.Mutex
	data       map[string][]byte
	expiries   map[string]time.Time
	commits    []keyExpiryCommitRecord
	deletes    []string
	failFind   error
	failCommit error
	failDelete error
}

func newKeyExpiryStore() *keyExpiryStore {
	return &keyExpiryStore{
		data:     make(map[string][]byte),
		expiries: make(map[string]time.Time),
	}
}

func (m *keyExpiryStore) Find(token string) ([]byte, bool, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	b, ok := m.data[token]
	if !ok {
		return nil, false, nil
	}
	return append([]byte(nil), b...), true, m.failFind
}

func (m *keyExpiryStore) Commit(token string, b []byte, expiry time.Time) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if m.failCommit != nil {
		return m.failCommit
	}
	m.data[token] = append([]byte(nil), b...)
	m.expiries[token] = expiry
	m.commits = append(m.commits, keyExpiryCommitRecord{
		token:  token,
		b:      append([]byte(nil), b...),
		expiry: expiry,
	})
	return nil
}

func (m *keyExpiryStore) Delete(token string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	delete(m.data, token)
	delete(m.expiries, token)
	m.deletes = append(m.deletes, token)
	return m.failDelete
}

func (m *keyExpiryStore) All() (map[string][]byte, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make(map[string][]byte, len(m.data))
	for token, b := range m.data {
		out[token] = append([]byte(nil), b...)
	}
	return out, nil
}

func (m *keyExpiryStore) commitCount() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.commits)
}

func (m *keyExpiryStore) lastCommit() keyExpiryCommitRecord {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.commits[len(m.commits)-1]
}

func (m *keyExpiryStore) deletedTokens() []string {
	m.mu.Lock()
	defer m.mu.Unlock()
	return append([]string(nil), m.deletes...)
}

// keyExpiryBaseTime is a fixed UTC instant used as the clock origin in all
// key-expiry tests.
var keyExpiryBaseTime = time.Date(2026, time.January, 2, 3, 4, 5, 0, time.UTC)

func newKeyExpiryTestManager(clock *manualClock, store *keyExpiryStore) *SessionManager {
	s := New()
	s.Clock = clock
	s.Store = store
	s.Lifetime = 24 * time.Hour
	// Most middleware assertions check cookie attributes explicitly; start
	// with non-persistent cookies so RememberMe behavior is not masked.
	s.Cookie.Persist = false
	return s
}

// seedKeyExpirySession starts a new session at the clock's current time,
// runs mutate against its context and commits it, returning the token.
func seedKeyExpirySession(t *testing.T, s *SessionManager, mutate func(context.Context)) string {
	t.Helper()
	ctx, err := s.Load(context.Background(), "")
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if mutate != nil {
		mutate(ctx)
	}
	token, _, err := s.Commit(ctx)
	if err != nil {
		t.Fatalf("Commit() error: %v", err)
	}
	if token == "" {
		t.Fatal("Commit() returned empty token")
	}
	return token
}

func serveKeyExpiryRequest(t *testing.T, h http.Handler, target string, cookie *http.Cookie) *httptest.ResponseRecorder {
	t.Helper()
	rec := httptest.NewRecorder()
	req := httptest.NewRequest(http.MethodGet, target, nil)
	if cookie != nil {
		req.AddCookie(cookie)
	}
	h.ServeHTTP(rec, req)
	return rec
}

func sessionCookieFromRecorder(t *testing.T, rec *httptest.ResponseRecorder, name string) *http.Cookie {
	t.Helper()
	for _, c := range rec.Result().Cookies() {
		if c.Name == name {
			return c
		}
	}
	t.Fatalf("no %q cookie in response: %q", name, rec.Header().Get("Set-Cookie"))
	return nil
}

func TestPutWithExpiryLifecycleAndBoundary(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	ctx, err := s.Load(context.Background(), "")
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}

	s.Put(ctx, "filters", "electronics,books")
	s.PutWithExpiry(ctx, "confirm_code", "483920", 2*time.Minute)

	if ttl, ok := s.RemainingTTL(ctx, "confirm_code"); !ok || ttl != 2*time.Minute {
		t.Fatalf("RemainingTTL() = %v, %v; want 2m0s, true", ttl, ok)
	}
	if ttl, ok := s.KeyTTL(ctx, "confirm_code"); !ok || ttl != 2*time.Minute {
		t.Fatalf("KeyTTL() alias = %v, %v; want 2m0s, true", ttl, ok)
	}
	if ttl, ok := s.TTL(ctx, "confirm_code"); !ok || ttl != 2*time.Minute {
		t.Fatalf("TTL() alias = %v, %v; want 2m0s, true", ttl, ok)
	}
	wantExpiry := keyExpiryBaseTime.Add(2 * time.Minute)
	if exp, ok := s.KeyExpiresAt(ctx, "confirm_code"); !ok || !exp.Equal(wantExpiry) {
		t.Fatalf("KeyExpiresAt() = %v, %v; want %v, true", exp, ok, wantExpiry)
	}
	if ttl, ok := s.RemainingTTL(ctx, "filters"); ok || ttl != 0 {
		t.Fatalf("ordinary key RemainingTTL() = %v, %v; want 0, false", ttl, ok)
	}
	if _, ok := s.RemainingTTL(ctx, "missing"); ok {
		t.Error("RemainingTTL() for missing key returned ok=true")
	}

	token, sessionExpiry, err := s.Commit(ctx)
	if err != nil {
		t.Fatalf("Commit() error: %v", err)
	}
	if want := keyExpiryBaseTime.Add(24 * time.Hour); !sessionExpiry.Equal(want) {
		t.Fatalf("session expiry = %v; want %v", sessionExpiry, want)
	}

	// 30 seconds in: the code is still valid with 90s remaining.
	clock.Advance(30 * time.Second)
	ctx2, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if got := s.GetString(ctx2, "confirm_code"); got != "483920" {
		t.Errorf("confirm_code = %q; want %q", got, "483920")
	}
	if got := s.GetString(ctx2, "filters"); got != "electronics,books" {
		t.Errorf("filters = %q; want %q", got, "electronics,books")
	}
	if ttl, ok := s.RemainingTTL(ctx2, "confirm_code"); !ok || ttl != 90*time.Second {
		t.Errorf("RemainingTTL() at T+30s = %v, %v; want 90s, true", ttl, ok)
	}
	if keys := s.Keys(ctx2); !reflect.DeepEqual(keys, []string{"confirm_code", "filters"}) {
		t.Errorf("Keys() = %v; want [confirm_code filters]", keys)
	}

	// Exactly at the expiry boundary: the inclusive rule hides the key.
	clock.Advance(90 * time.Second) // now = base + 2m
	ctx3, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if v := s.Get(ctx3, "confirm_code"); v != nil {
		t.Errorf("Get() at expiry boundary = %v; want nil", v)
	}
	if s.Exists(ctx3, "confirm_code") {
		t.Error("Exists() at expiry boundary = true; want false")
	}
	if v := s.Pop(ctx3, "confirm_code"); v != nil {
		t.Errorf("Pop() at expiry boundary = %v; want nil", v)
	}
	if ttl, ok := s.RemainingTTL(ctx3, "confirm_code"); ok || ttl != 0 {
		t.Errorf("RemainingTTL() at boundary = %v, %v; want 0, false", ttl, ok)
	}
	if keys := s.Keys(ctx3); !reflect.DeepEqual(keys, []string{"filters"}) {
		t.Errorf("Keys() at boundary = %v; want [filters]", keys)
	}
	if got := s.GetString(ctx3, "filters"); got != "electronics,books" {
		t.Errorf("ordinary value was lost during expiry cleanup: %q", got)
	}

	// Persist the cleanup and verify the wire format carries no stale key.
	if _, _, err := s.Commit(ctx3); err != nil {
		t.Fatalf("cleanup Commit() error: %v", err)
	}
	cleanup := store.lastCommit()
	if want := keyExpiryBaseTime.Add(24 * time.Hour); !cleanup.expiry.Equal(want) {
		t.Errorf("cleanup commit expiry = %v; want unchanged session expiry %v", cleanup.expiry, want)
	}
	deadline, values, expiries, err := s.decodeSession(cleanup.b)
	if err != nil {
		t.Fatalf("decodeSession() error: %v", err)
	}
	if !deadline.Equal(keyExpiryBaseTime.Add(24 * time.Hour)) {
		t.Errorf("persisted deadline = %v; want %v", deadline, keyExpiryBaseTime.Add(24*time.Hour))
	}
	if _, ok := expiries["confirm_code"]; ok {
		t.Error("expired key expiry metadata was persisted")
	}
	if _, ok := values["confirm_code"]; ok {
		t.Error("expired key value was persisted")
	}
	if values["filters"] != "electronics,books" {
		t.Errorf("persisted values = %#v; filters missing", values)
	}

	// A later load from the cleaned store still sees only the ordinary key.
	clock.Advance(time.Minute)
	ctx4, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if s.Exists(ctx4, "confirm_code") {
		t.Error("confirm_code resurrected after cleanup")
	}
	if got := s.GetString(ctx4, "filters"); got != "electronics,books" {
		t.Errorf("filters after cleanup = %q", got)
	}
}

func TestPutWithExpiryFixedReadPoint(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "filters", "kept")
		s.PutWithExpiry(ctx, "code", "123456", 2*time.Minute)
	})

	// Load at T+90s; the code expires at T+120s.
	clock.Advance(90 * time.Second)
	ctx, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}

	// Time moves past the expiry while the (simulated) page is rendering,
	// but the request's fixed read point remains T+90s.
	clock.Advance(40 * time.Second) // now T+130s

	if got := s.Get(ctx, "code"); got != "123456" {
		t.Fatalf("code changed visibility mid-request: Get() = %v", got)
	}
	if !s.Exists(ctx, "code") {
		t.Fatal("code disappeared via Exists mid-request")
	}
	if keys := s.Keys(ctx); !reflect.DeepEqual(keys, []string{"code", "filters"}) {
		t.Fatalf("Keys() mid-request = %v", keys)
	}
	if ttl, ok := s.RemainingTTL(ctx, "code"); !ok || ttl != 30*time.Second {
		t.Fatalf("RemainingTTL() mid-request = %v, %v; want 30s, true", ttl, ok)
	}
	// Repeated reads stay stable.
	if got := s.Get(ctx, "code"); got != "123456" {
		t.Fatalf("second Get() = %v; want stable value", got)
	}

	// A fresh load at the new clock time uses the new read point and sees
	// the expiry.
	ctx2, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if s.Get(ctx2, "code") != nil {
		t.Error("fresh load at T+130s still exposes expired code")
	}
	if got := s.GetString(ctx2, "filters"); got != "kept" {
		t.Errorf("filters = %q; want kept", got)
	}
}

func TestExpiredKeysInvisibleToAccessorsAndIterate(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "keep", "valid-value")
		s.PutWithExpiry(ctx, "old_code", "expired-code", time.Minute)
		s.PutWithExpiry(ctx, "fresh_code", "fresh", 10*time.Minute)
	})

	// old_code expires at T+60s; advance to T+120s.
	clock.Advance(2 * time.Minute)

	ctx, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	sd := ctx.Value(s.ContextKey).(*sessionData)

	if v := s.Get(ctx, "old_code"); v != nil {
		t.Errorf("Get(expired) = %v; want nil", v)
	}
	if got := s.Get(ctx, "keep"); got != "valid-value" {
		t.Errorf("valid ordinary value lost: Get(keep) = %v", got)
	}
	if got := s.Get(ctx, "fresh_code"); got != "fresh" {
		t.Errorf("valid expiring value lost: Get(fresh_code) = %v", got)
	}

	sd.mu.Lock()
	if len(sd.values) != 2 {
		t.Errorf("in-memory values len = %d (%#v); want 2", len(sd.values), sd.values)
	}
	if _, ok := sd.values["old_code"]; ok {
		t.Error("expired key remains in values map")
	}
	if _, ok := sd.keyExpiries["old_code"]; ok {
		t.Error("expired key metadata remains in keyExpiries map")
	}
	if !sd.cleaned {
		t.Error("cleaned flag was not set after loading expired keys")
	}
	sd.mu.Unlock()

	if s.Exists(ctx, "old_code") {
		t.Error("Exists(expired) = true; want false")
	}
	if keys := s.Keys(ctx); !reflect.DeepEqual(keys, []string{"fresh_code", "keep"}) {
		t.Errorf("Keys() = %v; want [fresh_code keep]", keys)
	}
	if v := s.Pop(ctx, "old_code"); v != nil {
		t.Errorf("Pop(expired) = %v; want nil", v)
	}
	if got := s.GetString(ctx, "keep"); got != "valid-value" {
		t.Errorf("Pop(expired) wiped keep: %q", got)
	}
	if got := s.GetString(ctx, "fresh_code"); got != "fresh" {
		t.Errorf("Pop(expired) wiped fresh_code: %q", got)
	}

	// Pop of a still-valid expiring key consumes both value and metadata.
	if v := s.Pop(ctx, "fresh_code"); v != "fresh" {
		t.Errorf("Pop(fresh_code) = %v; want fresh", v)
	}
	if s.Exists(ctx, "fresh_code") {
		t.Error("fresh_code still exists after Pop")
	}
	sd.mu.Lock()
	if _, ok := sd.keyExpiries["fresh_code"]; ok {
		t.Error("fresh_code metadata remains after Pop")
	}
	sd.mu.Unlock()

	// Pure reads against the context must not write to the store.
	if n := store.commitCount(); n != 1 {
		t.Errorf("read-only accessors caused %d store commits; want only the seed commit", n)
	}

	// Iterate applies the same per-key filtering at its fixed read point.
	var seen []string
	err = s.Iterate(context.Background(), func(ictx context.Context) error {
		seen = append(seen, s.Keys(ictx)...)
		if v := s.Get(ictx, "old_code"); v != nil {
			t.Errorf("Iterate exposed expired key: %v", v)
		}
		return nil
	})
	if err != nil {
		t.Fatalf("Iterate() error: %v", err)
	}
	sort.Strings(seen)
	if !reflect.DeepEqual(seen, []string{"fresh_code", "keep"}) {
		t.Errorf("Iterate keys = %v; want [fresh_code keep]", seen)
	}
}

func TestLoadAndSavePersistsCleanupForReadOnlyRequest(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "filters", "last-week")
		s.PutWithExpiry(ctx, "confirm_code", "483920", 2*time.Minute)
	})
	origExpiry := store.lastCommit().expiry

	clock.Advance(3 * time.Minute) // confirm_code expired

	mux := http.NewServeMux()
	mux.HandleFunc("/page", func(w http.ResponseWriter, r *http.Request) {
		// A read-only render: enumerate and read, then write the page body.
		_ = s.Keys(r.Context())
		if v := s.Get(r.Context(), "confirm_code"); v != nil {
			t.Errorf("handler saw expired confirm_code: %v", v)
		}
		if got := s.GetString(r.Context(), "filters"); got != "last-week" {
			t.Errorf("handler saw filters = %q; want last-week", got)
		}
		_, _ = w.Write([]byte("page rendered"))
	})
	handler := s.LoadAndSave(mux)

	rec := serveKeyExpiryRequest(t, handler, "/page", &http.Cookie{Name: s.Cookie.Name, Value: token})
	if rec.Code != http.StatusOK {
		t.Fatalf("rec.Code = %d, body = %q", rec.Code, rec.Body.String())
	}
	if rec.Body.String() != "page rendered" {
		t.Errorf("body = %q; want page rendered", rec.Body.String())
	}

	if n := store.commitCount(); n != 2 {
		t.Fatalf("store commits = %d; want seed + cleanup (2)", n)
	}
	cleanup := store.lastCommit()
	if cleanup.token != token {
		t.Errorf("cleanup commit token = %q; want %q", cleanup.token, token)
	}
	if !cleanup.expiry.Equal(origExpiry) {
		t.Errorf("cleanup changed session store expiry: got %v want %v (cleanup must not extend the session)", cleanup.expiry, origExpiry)
	}

	deadline, values, expiries, err := s.decodeSession(cleanup.b)
	if err != nil {
		t.Fatalf("decodeSession(cleanup) error: %v", err)
	}
	if !deadline.Equal(keyExpiryBaseTime.Add(24 * time.Hour)) {
		t.Errorf("cleanup changed absolute deadline: %v", deadline)
	}
	if _, ok := expiries["confirm_code"]; ok {
		t.Error("confirm_code expiry metadata survived cleanup commit")
	}
	if _, ok := values["confirm_code"]; ok {
		t.Error("confirm_code value survived cleanup commit")
	}
	if values["filters"] != "last-week" {
		t.Errorf("valid value lost in cleanup: %#v", values)
	}

	// Cookie.Persist is false and no __rememberMe exists: the cleanup-driven
	// cookie must stay a session cookie (no Max-Age/Expires).
	setCookie := rec.Header().Get("Set-Cookie")
	if strings.Contains(setCookie, "Max-Age=") || strings.Contains(setCookie, "Expires=") {
		t.Errorf("cleanup unexpectedly triggered a persistent cookie: %q", setCookie)
	}
	if !strings.Contains(setCookie, s.Cookie.Name+"="+token) {
		t.Errorf("Set-Cookie = %q; want token %q", setCookie, token)
	}
}

func TestLoadAndSavePersistsCleanupWhenHandlerWritesNothing(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "filters", "x")
		s.PutWithExpiry(ctx, "code", "c", time.Minute)
	})

	clock.Advance(2 * time.Minute)

	mux := http.NewServeMux()
	mux.HandleFunc("/empty", func(w http.ResponseWriter, r *http.Request) {
		_ = s.Keys(r.Context()) // read-only handler that writes no body/headers
	})
	handler := s.LoadAndSave(mux)

	rec := serveKeyExpiryRequest(t, handler, "/empty", &http.Cookie{Name: s.Cookie.Name, Value: token})
	if rec.Result().StatusCode != http.StatusOK {
		t.Fatalf("status = %d; want 200", rec.Result().StatusCode)
	}
	if n := store.commitCount(); n != 2 {
		t.Fatalf("commits = %d; want cleanup commit after empty response", n)
	}
	_, values, expiries, err := s.decodeSession(store.lastCommit().b)
	if err != nil {
		t.Fatalf("decode error: %v", err)
	}
	if _, ok := expiries["code"]; ok {
		t.Error("expired metadata not cleaned on empty-response request")
	}
	if _, ok := values["code"]; ok {
		t.Error("expired value not cleaned on empty-response request")
	}
	if values["filters"] != "x" {
		t.Errorf("valid value lost: %#v", values)
	}
}

func TestLoadAndSaveCleanupStoreErrorGoesToErrorFunc(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.PutWithExpiry(ctx, "code", "123", time.Minute)
	})
	clock.Advance(2 * time.Minute)

	wantErr := errors.New("store unavailable")
	store.failCommit = wantErr

	var (
		mu     sync.Mutex
		gotErr error
		called bool
	)
	s.ErrorFunc = func(w http.ResponseWriter, r *http.Request, err error) {
		mu.Lock()
		gotErr = err
		called = true
		mu.Unlock()
		w.WriteHeader(http.StatusInternalServerError)
		_, _ = fmt.Fprint(w, "error page")
	}

	mux := http.NewServeMux()
	mux.HandleFunc("/page", func(w http.ResponseWriter, r *http.Request) {
		_ = s.Keys(r.Context())
		_, _ = w.Write([]byte("hello"))
	})
	handler := s.LoadAndSave(mux)

	rec := serveKeyExpiryRequest(t, handler, "/page", &http.Cookie{Name: s.Cookie.Name, Value: token})

	mu.Lock()
	defer mu.Unlock()
	if !called {
		t.Fatal("ErrorFunc was not called for the failed cleanup commit")
	}
	if !errors.Is(gotErr, wantErr) {
		t.Errorf("ErrorFunc error = %v; want %v", gotErr, wantErr)
	}
	if rec.Code != http.StatusInternalServerError || rec.Body.String() != "error page" {
		t.Errorf("rec = code %d body %q; want 500 / error page", rec.Code, rec.Body.String())
	}
}

func TestLoadAndSaveCleanupPreservesRememberMeFlag(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store) // Cookie.Persist = false

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.RememberMe(ctx, true)
		s.Put(ctx, "filters", "x")
		s.PutWithExpiry(ctx, "code", "c", time.Minute)
	})

	clock.Advance(2 * time.Minute)

	mux := http.NewServeMux()
	mux.HandleFunc("/page", func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write([]byte("ok"))
	})
	handler := s.LoadAndSave(mux)

	rec := serveKeyExpiryRequest(t, handler, "/page", &http.Cookie{Name: s.Cookie.Name, Value: token})
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d body = %q", rec.Code, rec.Body.String())
	}

	setCookie := rec.Header().Get("Set-Cookie")
	if !strings.Contains(setCookie, "Max-Age=") || !strings.Contains(setCookie, "Expires=") {
		t.Errorf("existing RememberMe flag was not honored after cleanup: %q", setCookie)
	}

	_, values, _, err := s.decodeSession(store.lastCommit().b)
	if err != nil {
		t.Fatalf("decode error: %v", err)
	}
	if values["__rememberMe"] != true {
		t.Errorf("__rememberMe = %v; want true (cleanup must not remove it)", values["__rememberMe"])
	}
}

func TestPutWithExpirySurvivesRenewToken(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token1 := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "filters", "days")
		s.PutWithExpiry(ctx, "code", "483920", 2*time.Minute)
	})

	clock.Advance(time.Minute)

	ctx, err := s.Load(context.Background(), token1)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if err := s.RenewToken(ctx); err != nil {
		t.Fatalf("RenewToken() error: %v", err)
	}
	token2 := s.Token(ctx)
	if token2 == "" || token2 == token1 {
		t.Fatalf("token not renewed: %q -> %q", token1, token2)
	}

	newExpiry, _, err := s.Commit(ctx)
	if err != nil {
		t.Fatalf("Commit() after RenewToken error: %v", err)
	}
	if newExpiry != token2 {
		t.Fatalf("Commit token = %q; context token = %q", newExpiry, token2)
	}

	if _, found, err := store.Find(token1); err != nil || found {
		t.Errorf("old token still findable (found=%v err=%v)", found, err)
	}
	if deleted := store.deletedTokens(); !reflect.DeepEqual(deleted, []string{token1}) {
		t.Errorf("deleted tokens = %v; want [%s]", deleted, token1)
	}

	rec := store.lastCommit()
	if rec.token != token2 {
		t.Fatalf("last commit token = %q; want %q", rec.token, token2)
	}
	deadline, values, expiries, err := s.decodeSession(rec.b)
	if err != nil {
		t.Fatalf("decodeSession error: %v", err)
	}
	if values["filters"] != "days" || values["code"] != "483920" {
		t.Errorf("data not retained across RenewToken: %#v", values)
	}
	if got := expiries["code"]; !got.Equal(keyExpiryBaseTime.Add(2 * time.Minute)) {
		t.Errorf("code absolute expiry = %v; want %v (independent expiry is not reset by RenewToken)", got, keyExpiryBaseTime.Add(2*time.Minute))
	}
	wantDeadline := keyExpiryBaseTime.Add(time.Minute).Add(24 * time.Hour)
	if !deadline.Equal(wantDeadline) {
		t.Errorf("RenewToken deadline = %v; want reset to %v", deadline, wantDeadline)
	}
	if !rec.expiry.Equal(wantDeadline) {
		t.Errorf("store expiry after renew = %v; want %v", rec.expiry, wantDeadline)
	}

	// The independent code expiry still takes effect on the renewed session.
	clock.Advance(3 * time.Minute) // now T+4m; code expired at T+2m
	ctx2, err := s.Load(context.Background(), token2)
	if err != nil {
		t.Fatalf("Load() renewed error: %v", err)
	}
	if s.Get(ctx2, "code") != nil {
		t.Error("expired code visible on renewed session")
	}
	if got := s.GetString(ctx2, "filters"); got != "days" {
		t.Errorf("filters on renewed session = %q", got)
	}
}

func TestPutWithExpiryClear(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	token := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "filters", "x")
		s.PutWithExpiry(ctx, "code", "c", 2*time.Minute)
	})

	ctx, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if err := s.Clear(ctx); err != nil {
		t.Fatalf("Clear() error: %v", err)
	}
	if keys := s.Keys(ctx); len(keys) != 0 {
		t.Errorf("Keys() after Clear = %v; want empty", keys)
	}
	sd := ctx.Value(s.ContextKey).(*sessionData)
	sd.mu.Lock()
	if len(sd.values) != 0 || len(sd.keyExpiries) != 0 {
		t.Errorf("maps not cleared: values=%#v expiries=%#v", sd.values, sd.keyExpiries)
	}
	sd.mu.Unlock()

	if _, _, err := s.Commit(ctx); err != nil {
		t.Fatalf("Commit() after Clear error: %v", err)
	}
	_, values, expiries, err := s.decodeSession(store.lastCommit().b)
	if err != nil {
		t.Fatalf("decode error: %v", err)
	}
	if len(values) != 0 || len(expiries) != 0 {
		t.Errorf("persisted session after Clear: values=%#v expiries=%#v", values, expiries)
	}

	ctx2, err := s.Load(context.Background(), token)
	if err != nil {
		t.Fatalf("Load() after clear error: %v", err)
	}
	if keys := s.Keys(ctx2); len(keys) != 0 {
		t.Errorf("reloaded keys = %v; want empty", keys)
	}

	// Clear also works after the per-key entries have already been purged by
	// Load at an advanced clock.
	clock.Advance(3 * time.Minute)
	token2 := seedKeyExpirySession(t, s, func(ctx context.Context) {
		s.Put(ctx, "keep", "k")
		s.PutWithExpiry(ctx, "code", "c", time.Minute)
	})
	clock.Advance(2 * time.Minute)
	ctx3, err := s.Load(context.Background(), token2)
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}
	if s.Exists(ctx3, "code") {
		t.Fatal("code should already be purged at the advanced read point")
	}
	if err := s.Clear(ctx3); err != nil {
		t.Fatalf("Clear() after purge error: %v", err)
	}
	if s.Status(ctx3) != Modified {
		t.Errorf("Status after Clear with remaining data = %v; want Modified", s.Status(ctx3))
	}
	if _, _, err := s.Commit(ctx3); err != nil {
		t.Fatalf("Commit() error: %v", err)
	}
	_, values3, expiries3, err := s.decodeSession(store.lastCommit().b)
	if err != nil {
		t.Fatalf("decode error: %v", err)
	}
	if len(values3) != 0 || len(expiries3) != 0 {
		t.Errorf("Clear after purge left data: values=%#v expiries=%#v", values3, expiries3)
	}
}

func TestGobCodecDecodesLegacyPayloadWithoutExpiryMetadata(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	// Encode a payload in the original on-wire shape used before per-key
	// expiry: an anonymous struct with only Deadline and Values.
	legacyDeadline := keyExpiryBaseTime.Add(24 * time.Hour)
	legacyValues := map[string]interface{}{
		"filters":      "electronics",
		"KeyExpiries":  "a-ordinary-user-key", // deliberately names the new codec field
		"__rememberMe": true,
		"":             "empty-key-value",
	}
	var buf bytes.Buffer
	if err := gob.NewEncoder(&buf).Encode(&struct {
		Deadline time.Time
		Values   map[string]interface{}
	}{
		Deadline: legacyDeadline,
		Values:   legacyValues,
	}); err != nil {
		t.Fatalf("encode legacy payload: %v", err)
	}

	if err := store.Commit("legacy-token", buf.Bytes(), legacyDeadline); err != nil {
		t.Fatalf("store.Commit: %v", err)
	}

	clock.Advance(time.Hour) // well within the legacy deadline

	ctx, err := s.Load(context.Background(), "legacy-token")
	if err != nil {
		t.Fatalf("Load() legacy codec data error: %v", err)
	}
	if got := s.GetString(ctx, "filters"); got != "electronics" {
		t.Errorf("legacy filters = %q; want electronics", got)
	}
	if got := s.GetString(ctx, "KeyExpiries"); got != "a-ordinary-user-key" {
		t.Errorf("arbitrary key %q collided with internal metadata: got %q", "KeyExpiries", got)
	}
	if !s.GetBool(ctx, "__rememberMe") {
		t.Error("legacy __rememberMe bool was not decoded")
	}
	if got := s.GetString(ctx, ""); got != "empty-key-value" {
		t.Errorf("empty-string key = %q; want empty-key-value", got)
	}
	wantKeys := []string{"", "KeyExpiries", "__rememberMe", "filters"}
	if keys := s.Keys(ctx); !reflect.DeepEqual(keys, wantKeys) {
		t.Errorf("legacy Keys() = %v; want %v", keys, wantKeys)
	}
	if _, ok := s.RemainingTTL(ctx, "KeyExpiries"); ok {
		t.Error("legacy ordinary key unexpectedly reported independent expiry")
	}

	// The stable Codec interface itself still decodes the old bytes.
	deadline, values, err := s.Codec.Decode(buf.Bytes())
	if err != nil {
		t.Fatalf("Codec.Decode() legacy error: %v", err)
	}
	if !deadline.Equal(legacyDeadline) || values["filters"] != "electronics" {
		t.Errorf("Codec.Decode() returned deadline=%v values=%#v", deadline, values)
	}
}

func TestGobCodecKeyExpiryRoundTrip(t *testing.T) {
	t.Parallel()

	codec := GobCodec{}
	deadline := keyExpiryBaseTime.Add(24 * time.Hour)
	expiries := map[string]time.Time{
		"confirm_code": keyExpiryBaseTime.Add(2 * time.Minute),
		"":             keyExpiryBaseTime.Add(time.Hour),
		"KeyExpiries":  keyExpiryBaseTime.Add(3 * time.Hour),
		"a/b?c=d":      keyExpiryBaseTime.Add(4 * time.Hour),
	}
	values := map[string]interface{}{
		"confirm_code": "483920",
		"answer":       42,
		"flag":         true,
		"KeyExpiries":  "user-value",
	}

	b, err := codec.EncodeWithKeyExpiry(deadline, values, expiries)
	if err != nil {
		t.Fatalf("EncodeWithKeyExpiry() error: %v", err)
	}

	gotDeadline, gotValues, gotExpiries, err := codec.DecodeWithKeyExpiry(b)
	if err != nil {
		t.Fatalf("DecodeWithKeyExpiry() error: %v", err)
	}
	if !gotDeadline.Equal(deadline) {
		t.Errorf("deadline = %v; want %v", gotDeadline, deadline)
	}
	if gotValues["confirm_code"] != "483920" || gotValues["answer"] != 42 || gotValues["flag"] != true {
		t.Errorf("values round trip mismatch: %#v", gotValues)
	}
	if gotValues["KeyExpiries"] != "user-value" {
		t.Errorf("user key named KeyExpiries was mangled: %#v", gotValues)
	}
	if len(gotExpiries) != len(expiries) {
		t.Fatalf("expiries len = %d; want %d (%#v)", len(gotExpiries), len(expiries), gotExpiries)
	}
	for key, want := range expiries {
		got, ok := gotExpiries[key]
		if !ok {
			t.Errorf("expiry for key %q missing after round trip", key)
			continue
		}
		if !got.Equal(want) {
			t.Errorf("expiry[%q] = %v; want %v", key, got, want)
		}
	}

	// The base Encode/Decode pair remains the nil-metadata path.
	b2, err := codec.Encode(deadline, values)
	if err != nil {
		t.Fatalf("Encode() error: %v", err)
	}
	d2, v2, err := codec.Decode(b2)
	if err != nil {
		t.Fatalf("Decode() error: %v", err)
	}
	if !d2.Equal(deadline) || v2["confirm_code"] != "483920" {
		t.Errorf("base Codec round trip mismatch: d=%v v=%#v", d2, v2)
	}
	_, _, exp2, err := codec.DecodeWithKeyExpiry(b2)
	if err != nil {
		t.Fatalf("DecodeWithKeyExpiry via base payload error: %v", err)
	}
	if len(exp2) != 0 {
		t.Errorf("base-encoded payload produced expiries %#v; want empty", exp2)
	}
}

func TestSessionManagerClockSeam(t *testing.T) {
	t.Parallel()

	s := New()
	if s.Clock == nil {
		t.Fatal("New() should install a default Clock")
	}

	fixed := keyExpiryBaseTime
	s.Clock = ClockFunc(func() time.Time { return fixed })
	if got := s.now(); !got.Equal(fixed) {
		t.Errorf("now() with ClockFunc = %v; want %v", got, fixed)
	}

	// A nil clock falls back to time.Now rather than panicking.
	s.Clock = nil
	before := time.Now()
	got := s.now()
	after := time.Now()
	if got.Before(before.Add(-time.Second)) || got.After(after.Add(time.Second)) {
		t.Errorf("nil clock fallback returned implausible time %v", got)
	}
}

func TestPutWithExpiryNonPositiveTTLIsImmediatelyExpired(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	s := newKeyExpiryTestManager(clock, newKeyExpiryStore())

	ctx, err := s.Load(context.Background(), "")
	if err != nil {
		t.Fatalf("Load() error: %v", err)
	}

	s.PutWithExpiry(ctx, "zero", "v", 0)
	if v := s.Get(ctx, "zero"); v != nil {
		t.Errorf("zero TTL key Get() = %v; want nil", v)
	}
	if s.Exists(ctx, "zero") {
		t.Error("zero TTL key Exists() = true; want false")
	}

	s.PutWithExpiry(ctx, "negative", "v", -time.Second)
	if s.Exists(ctx, "negative") {
		t.Error("negative TTL key is visible")
	}
	if keys := s.Keys(ctx); len(keys) != 0 {
		t.Errorf("Keys() = %v; want empty", keys)
	}
}

// TestConfirmationCodeHTTPEndToEnd drives the confirmation-code flow through
// LoadAndSave with a recorder (no network listener) and the replaceable clock.
func TestConfirmationCodeHTTPEndToEnd(t *testing.T) {
	t.Parallel()

	clock := newManualClock(keyExpiryBaseTime)
	store := newKeyExpiryStore()
	s := newKeyExpiryTestManager(clock, store)

	mux := http.NewServeMux()
	mux.HandleFunc("/issue", func(w http.ResponseWriter, r *http.Request) {
		code := "483920"
		s.PutWithExpiry(r.Context(), "confirm_code", code, 2*time.Minute)
		ttl, _ := s.RemainingTTL(r.Context(), "confirm_code")
		fmt.Fprintf(w, "issued %s ttl=%d", code, int(ttl.Seconds()))
	})
	mux.HandleFunc("/verify", func(w http.ResponseWriter, r *http.Request) {
		code := r.URL.Query().Get("code")
		stored := s.PopString(r.Context(), "confirm_code")
		if stored == "" || stored != code {
			http.Error(w, "invalid or expired", http.StatusBadRequest)
			return
		}
		fmt.Fprint(w, "verified")
	})
	handler := s.LoadAndSave(mux)

	// Issue at T0.
	rec1 := serveKeyExpiryRequest(t, handler, "/issue", nil)
	if rec1.Code != http.StatusOK {
		t.Fatalf("issue status = %d body=%s", rec1.Code, rec1.Body.String())
	}
	if body := rec1.Body.String(); body != "issued 483920 ttl=120" {
		t.Fatalf("issue body = %q", body)
	}
	cookie := sessionCookieFromRecorder(t, rec1, s.Cookie.Name)

	// Verify immediately: one-time code consumed.
	rec2 := serveKeyExpiryRequest(t, handler, "/verify?code=483920", cookie)
	if rec2.Code != http.StatusOK || rec2.Body.String() != "verified" {
		t.Fatalf("first verify: code=%d body=%q", rec2.Code, rec2.Body.String())
	}

	// Replay with the same code fails because Pop consumed it.
	rec3 := serveKeyExpiryRequest(t, handler, "/verify?code=483920", cookie)
	if rec3.Code != http.StatusBadRequest {
		t.Fatalf("replay status = %d; want 400", rec3.Code)
	}

	// A fresh code that is past its 2-minute TTL is rejected as expired.
	rec4 := serveKeyExpiryRequest(t, handler, "/issue", cookie)
	if rec4.Code != http.StatusOK {
		t.Fatalf("re-issue status = %d", rec4.Code)
	}
	clock.Advance(3 * time.Minute)
	rec5 := serveKeyExpiryRequest(t, handler, "/verify?code=483920", cookie)
	if rec5.Code != http.StatusBadRequest {
		t.Fatalf("expired verify status = %d; want 400", rec5.Code)
	}
}
