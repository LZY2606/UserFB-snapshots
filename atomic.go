// Copyright 2026 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"fmt"
	"net/http"
	"sort"

	"github.com/gorilla/securecookie"
)

// Atomic batch saves --------------------------------------------------------
//
// A response may update several named sessions at once. The ordinary
// Session.Save / Registry.Save path writes each session's Set-Cookie header
// as soon as that session is encoded, so a failure on a later session can
// leave earlier new cookies already appended to the ResponseWriter.
//
// The atomic entry point (Registry.SaveAtomic / SaveAtomic) splits the save
// into two phases:
//
//  1. Prepare: every registered session is validated and encoded into a
//     ready-to-write cookie. Nothing touches the ResponseWriter or any
//     external store state.
//  2. Commit: only after the whole group prepared successfully are all
//     Set-Cookie headers appended to the ResponseWriter.
//
// If any session has an un-encodable value, an invalid cookie name or
// invalid options, Prepare returns an error and the ResponseWriter headers
// are left exactly as the caller left them. The handler may fix the problem
// and retry the same request.
//
// Stores that cannot prepare without side effects (for example a store that
// writes a file or performs a network write during Save) must not implement
// AtomicPreparer. SaveAtomic detects such stores during the capability scan
// that runs before any preparation or save and returns a clear error instead
// of pretending that already-performed writes could be rolled back.

// PreparedSession is a session whose save result has been fully prepared
// (validated and encoded) but not yet committed to a ResponseWriter.
type PreparedSession struct {
	// Session is the session that was prepared.
	Session *Session
	// Cookie is the ready-to-write cookie. It is nil for preparers whose
	// commit mechanism is not cookie based; the atomic batch commit only
	// writes non-nil cookies.
	Cookie *http.Cookie
}

// AtomicPreparer is an optional capability implemented by Store types that
// can prepare a session's complete commit-ready result without writing to
// the ResponseWriter or mutating external state (files, network services,
// ...).
//
// CookieStore implements AtomicPreparer: Prepare only runs securecookie
// encoding and builds the http.Cookie, mirroring the encoding half of
// CookieStore.Save.
type AtomicPreparer interface {
	// Prepare validates and encodes s and returns the cookie that Save would
	// otherwise append. It must not write to r's ResponseWriter (which is
	// not even passed) and must not perform external writes.
	Prepare(r *http.Request, s *Session) (*PreparedSession, error)
}

// AtomicBatch is the fully prepared result of saving all sessions
// registered in a request Registry as one atomic group.
//
// Obtain one with Registry.PrepareAtomic (or the package-level
// PrepareAtomic), inspect it with Cookies, and commit it with Commit. The
// convenience method Registry.SaveAtomic runs prepare and commit together.
type AtomicBatch struct {
	registry *Registry
	items    []*atomicItem
}

type atomicItem struct {
	session  *Session
	prepared *PreparedSession
}

// Cookies returns the prepared cookies in deterministic registry order.
// The cookies are ready to be passed to http.SetCookie; they are not written
// until Commit.
func (b *AtomicBatch) Cookies() []*http.Cookie {
	if b == nil {
		return nil
	}
	cookies := make([]*http.Cookie, 0, len(b.items))
	for _, item := range b.items {
		if item.prepared != nil && item.prepared.Cookie != nil {
			cookies = append(cookies, item.prepared.Cookie)
		}
	}
	return cookies
}

// Len returns the number of prepared sessions in the batch.
func (b *AtomicBatch) Len() int {
	if b == nil {
		return 0
	}
	return len(b.items)
}

// Commit appends every prepared cookie to w. It must be called only after
// PrepareAtomic succeeded for the entire group: all encoding and validation
// already completed, so the commit phase appends the whole group without a
// per-session failure path.
func (b *AtomicBatch) Commit(w http.ResponseWriter) error {
	if b == nil {
		return fmt.Errorf("sessions: cannot commit a nil atomic batch")
	}
	for _, item := range b.items {
		http.SetCookie(w, item.prepared.Cookie)
		// The read flash views of this session are now confirmed: their
		// dequeued batches are reflected in the encoded cookie.
		item.session.confirmFlashViews()
	}
	return nil
}

// PrepareAtomic validates and encodes every session registered in the
// registry without touching a ResponseWriter.
//
// The whole group is checked for AtomicPreparer support and structural
// validity before any store's Prepare is invoked; afterward every session
// is encoded and all encoding errors are collected into a MultiError. On
// success the returned AtomicBatch can be committed with Commit.
func (r *Registry) PrepareAtomic() (*AtomicBatch, error) {
	if r == nil {
		return nil, fmt.Errorf("sessions: nil registry")
	}
	names := make([]string, 0, len(r.sessions))
	for name := range r.sessions {
		names = append(names, name)
	}
	sort.Strings(names)

	// Phase 0: capability scan and structural validation for the entire group.
	// This runs before any Prepare/Save call so that an unsupported custom
	// store is reported with zero store invocations.
	var preErrs MultiError
	for _, name := range names {
		info := r.sessions[name]
		session := info.s
		switch {
		case session == nil:
			preErrs = append(preErrs, fmt.Errorf(
				"sessions: nil session registered for %q", name))
		case session.store == nil:
			preErrs = append(preErrs, fmt.Errorf(
				"sessions: missing store for session %q", name))
		default:
			if _, ok := session.store.(AtomicPreparer); !ok {
				preErrs = append(preErrs, fmt.Errorf(
					"sessions: store %T for session %q does not support atomic "+
						"preparation; refusing to save the group because its writes "+
						"cannot be rolled back", session.store, name))
			}
			if !isCookieNameValid(session.Name()) {
				preErrs = append(preErrs, fmt.Errorf(
					"sessions: invalid character in cookie name: %s", session.Name()))
			}
			if session.Options == nil {
				preErrs = append(preErrs, fmt.Errorf(
					"sessions: session %q has nil options", session.Name()))
			} else if err := validateAtomicOptions(session.Name(), session.Options); err != nil {
				preErrs = append(preErrs, err)
			}
		}
	}
	if preErrs != nil {
		return nil, preErrs
	}

	// Phase 1: prepare (encode) every session. Errors are aggregated; no
	// ResponseWriter is touched here.
	batch := &AtomicBatch{registry: r}
	var encodeErrs MultiError
	for _, name := range names {
		session := r.sessions[name].s
		preparer := session.store.(AtomicPreparer)
		prepared, err := preparer.Prepare(r.request, session)
		if err != nil {
			encodeErrs = append(encodeErrs, fmt.Errorf(
				"sessions: error preparing session %q -- %v", name, err))
			continue
		}
		if prepared == nil || prepared.Cookie == nil {
			encodeErrs = append(encodeErrs, fmt.Errorf(
				"sessions: store %T returned no cookie for session %q",
				session.store, name))
			continue
		}
		batch.items = append(batch.items, &atomicItem{
			session:  session,
			prepared: prepared,
		})
	}
	if encodeErrs != nil {
		return nil, encodeErrs
	}
	return batch, nil
}

// SaveAtomic prepares all sessions registered for the current request and,
// only if every session succeeds, appends all of their Set-Cookie headers
// to w.
//
// On any preparation error the ResponseWriter headers are unchanged: no new
// cookie from the group has been appended. The error is a MultiError when
// several sessions failed.
func (r *Registry) SaveAtomic(w http.ResponseWriter) error {
	batch, err := r.PrepareAtomic()
	if err != nil {
		return err
	}
	return batch.Commit(w)
}

// SaveAtomic atomically saves all sessions used during the current request
// (see GetRegistry). It is the package-level entry point corresponding to
// Registry.SaveAtomic.
func SaveAtomic(r *http.Request, w http.ResponseWriter) error {
	return GetRegistry(r).SaveAtomic(w)
}

// PrepareAtomic prepares all sessions used during the current request as one
// atomic group without writing headers. Commit the result with
// AtomicBatch.Commit.
func PrepareAtomic(r *http.Request) (*AtomicBatch, error) {
	return GetRegistry(r).PrepareAtomic()
}

// AtomicSave is an alias for SaveAtomic.
func AtomicSave(r *http.Request, w http.ResponseWriter) error {
	return SaveAtomic(r, w)
}

// AtomicSave is an alias for Registry.SaveAtomic.
func (r *Registry) AtomicSave(w http.ResponseWriter) error {
	return r.SaveAtomic(w)
}

// validateAtomicOptions checks the Options fields that map to cookie
// attributes and are not fully covered by http.Cookie.Valid across Go
// releases.
func validateAtomicOptions(name string, opts *Options) error {
	switch opts.SameSite {
	case 0,
		http.SameSiteDefaultMode,
		http.SameSiteLaxMode,
		http.SameSiteStrictMode,
		http.SameSiteNoneMode:
	default:
		return fmt.Errorf("sessions: session %q has invalid SameSite value %d",
			name, opts.SameSite)
	}
	if path := opts.Path; path != "" && path[0] != '/' {
		return fmt.Errorf("sessions: session %q has invalid cookie path %q",
			name, path)
	}
	return nil
}

// CookieStore atomic preparation ------------------------------------------------

// Prepare encodes the session into a ready-to-write http.Cookie without
// touching the ResponseWriter or any external state. It is the preparation
// half of CookieStore.Save and makes CookieStore usable with the atomic
// batch entry point.
func (s *CookieStore) Prepare(r *http.Request, session *Session) (*PreparedSession, error) {
	if session == nil {
		return nil, fmt.Errorf("sessions: cannot prepare a nil session")
	}
	if session.Options == nil {
		return nil, fmt.Errorf("sessions: session %q has nil options", session.Name())
	}
	if !isCookieNameValid(session.Name()) {
		return nil, fmt.Errorf("sessions: invalid character in cookie name: %s",
			session.Name())
	}
	if err := validateAtomicOptions(session.Name(), session.Options); err != nil {
		return nil, err
	}

	encoded, err := securecookie.EncodeMulti(session.Name(), session.Values,
		s.Codecs...)
	if err != nil {
		return nil, err
	}
	cookie := NewCookie(session.Name(), encoded, session.Options)
	if err := cookie.Valid(); err != nil {
		return nil, fmt.Errorf("sessions: invalid cookie for session %q -- %w",
			session.Name(), err)
	}
	return &PreparedSession{Session: session, Cookie: cookie}, nil
}

// Confirmable flash read views -------------------------------------------------

// FlashView is a confirmable, request-scoped read of one named flash group
// of a Session.
//
// Obtain a view with Session.FlashView. The first call for a session and
// flash key dequeues that batch from Session.Values, following the same
// read-until-consumed lifecycle as Session.Flashes; every later call for the
// same key returns the same view, so the batch is dequeued at most once.
//
// The view retains the read batch even when an atomic save fails during
// preparation: after the problem is fixed, the same request can retry the
// atomic save and the view still yields the original batch. Once the atomic
// save commits successfully the view is marked confirmed and the encoded
// cookie no longer contains the read batch.
//
// Flash values added to the same group after the view was obtained are not
// part of the snapshot batch. Because taking the view removed the group
// key from Session.Values, a later Session.AddFlash starts a fresh group
// that the same atomic save encodes into the cookie, so those new flashes
// survive into the next request instead of being deleted together with the
// read batch.
type FlashView struct {
	session   *Session
	key       string
	flashes   []interface{}
	confirmed bool
}

// Key returns the flash group key read by this view ("_flash" by default).
func (v *FlashView) Key() string {
	return v.key
}

// Flashes returns the batch captured when the view was obtained. The
// returned slice is a copy owned by the view and remains stable across
// retries.
func (v *FlashView) Flashes() []interface{} {
	return v.flashes
}

// Len returns the number of flashes in the read batch.
func (v *FlashView) Len() int {
	return len(v.flashes)
}

// Confirmed reports whether the batch has been committed by a successful
// atomic save.
func (v *FlashView) Confirmed() bool {
	return v.confirmed
}

// FlashView returns the confirmable flash read view for the named flash
// group.
//
// A single optional argument selects the flash key; when omitted the default
// flashesKey ("_flash") is used, matching Session.Flashes and
// Session.AddFlash. Repeated calls for the same session and key return the
// same *FlashView and never dequeue the group a second time.
func (s *Session) FlashView(vars ...string) *FlashView {
	key := flashesKey
	if len(vars) > 0 && vars[0] != "" {
		key = vars[0]
	}
	if s.flashViews == nil {
		s.flashViews = make(map[string]*FlashView)
	}
	if view, ok := s.flashViews[key]; ok {
		return view
	}

	var batch []interface{}
	if raw, ok := s.Values[key]; ok {
		if grouped, ok := raw.([]interface{}); ok {
			batch = grouped
		}
		// Dequeue the group. The view owns the batch from this point on;
		// removing the key also isolates flashes added after the read.
		delete(s.Values, key)
	}
	snapshot := make([]interface{}, len(batch))
	copy(snapshot, batch)

	view := &FlashView{
		session: s,
		key:     key,
		flashes: snapshot,
	}
	s.flashViews[key] = view
	return view
}

// confirmFlashViews marks all flash views of the session as committed.
// It is called by AtomicBatch.Commit after the session's cookie is appended.
func (s *Session) confirmFlashViews() {
	for _, view := range s.flashViews {
		view.confirmed = true
	}
}
