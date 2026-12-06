// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"errors"
	"net/http"
	"strconv"

	"github.com/gorilla/securecookie"
)

// PreparableStore is implemented by stores whose Save operation can be split
// into a preparation phase and a commit phase.
//
// PrepareSession must encode everything Save would write, but it must not
// touch the ResponseWriter and must not perform any externally visible
// mutation (no file or network writes). The returned PreparedSession is
// committed later by CommitSession; a store that cannot guarantee that a
// failed preparation leaves the world untouched must not implement this
// interface.
//
// The atomic save entry points (Registry.AtomicSave and the package-level
// AtomicSave) require every participating store to implement
// PreparableStore. A store that only implements Store is rejected before any
// store method is called, so an implementation that cannot roll back a file
// or network write never gets a chance to perform one.
type PreparableStore interface {
	Store

	// PrepareSession encodes the session without writing anything.
	PrepareSession(r *http.Request, s *Session) (*PreparedSession, error)
}

// PreparedSession is the side-effect-free result of preparing a session for
// an atomic save. CommitSession is the only operation allowed to touch the
// ResponseWriter.
//
// A PreparableStore implementation builds one with its validated Cookie;
// the unexported commit hook is reserved for stores inside this package.
type PreparedSession struct {
	// Cookie is the fully built, validated Set-Cookie header value.
	Cookie *http.Cookie

	// commit, when non-nil, performs the store-specific part of the save.
	// It is invoked only after every session of the atomic batch has been
	// prepared successfully.
	commit func(w http.ResponseWriter) error
}

// CommitSession writes the prepared session to the response. It must be
// called at most once and only as part of an atomic save, after all sessions
// have been prepared.
func (p *PreparedSession) CommitSession(w http.ResponseWriter) error {
	if p == nil {
		return errors.New("sessions: cannot commit a nil prepared session")
	}
	if p.Cookie == nil {
		return errors.New("sessions: prepared session is missing its cookie")
	}
	http.SetCookie(w, p.Cookie)
	if p.commit != nil {
		return p.commit(w)
	}
	return nil
}

// PrepareSession implements PreparableStore for CookieStore.
//
// It mirrors CookieStore.Save up to, but not including, the SetCookie call:
// the session values are encoded and the resulting cookie is validated. No
// response header is written and no external state changes, so a failure in
// any session of an atomic batch leaves the response untouched.
func (s *CookieStore) PrepareSession(r *http.Request,
	session *Session) (*PreparedSession, error) {
	if session == nil {
		return nil, errors.New("sessions: cannot prepare a nil session")
	}
	if session.Options == nil {
		return nil, errors.New("sessions: missing options for session " +
			session.Name())
	}
	encoded, err := securecookie.EncodeMulti(session.Name(), session.Values,
		s.Codecs...)
	if err != nil {
		return nil, err
	}
	cookie := NewCookie(session.Name(), encoded, session.Options)
	if err := cookie.Valid(); err != nil {
		return nil, err
	}
	return &PreparedSession{Cookie: cookie}, nil
}

// AtomicSave atomically saves all sessions registered for the current
// request.
//
// Every session is prepared first: its values are encoded and its cookie is
// validated without touching w. Only when all sessions prepare successfully
// are the Set-Cookie headers appended to w, in a single step. If any session
// has an unencodable value, an invalid cookie name or invalid options, the
// error is returned and the response, including any headers it already
// carried, is left exactly as it was.
//
// All participating stores must implement PreparableStore. A store that does
// not support preparation is reported as an error before any store save
// method is called, because such a store cannot promise that a failed batch
// can be rolled back.
func (s *Registry) AtomicSave(w http.ResponseWriter) error {
	type preparedSession struct {
		session *Session
		prep    *PreparedSession
	}

	// First pass: reject the whole batch if any store cannot promise
	// side-effect-free preparation. Nothing is encoded or written yet, so a
	// store that cannot roll back file or network writes is never called.
	preparable := make(map[string]PreparableStore, len(s.sessions))
	for name, info := range s.sessions {
		session := info.s
		if session == nil || session.store == nil {
			return unsupportedAtomicError(name, errors.New(
				"sessions: missing store for session"))
		}
		store, ok := session.store.(PreparableStore)
		if !ok {
			return unsupportedAtomicError(name, nil)
		}
		preparable[name] = store
	}

	// Second pass: encode and validate every session without touching w.
	prepared := make([]preparedSession, 0, len(s.sessions))
	for name, info := range s.sessions {
		session := info.s
		prep, err := preparable[name].PrepareSession(s.request, session)
		if err != nil {
			return &AtomicSaveError{SessionName: name, Err: err}
		}
		prepared = append(prepared, preparedSession{
			session: session, prep: prep})
	}

	// All sessions encoded and validated: commit in one step so no partial
	// batch can reach the response.
	for _, item := range prepared {
		if err := item.prep.CommitSession(w); err != nil {
			return err
		}
	}
	// The dequeued flash batches were absent from the encoded values and are
	// therefore gone for good; release the in-request views. Flashes added
	// after a view was taken were encoded and survive for the next request.
	for _, item := range prepared {
		item.session.confirmFlashViews()
	}
	return nil
}

// AtomicSave atomically saves all sessions used during the current request.
//
// See Registry.AtomicSave for the preparation and failure semantics. The
// classic Save entry point keeps its original, non-atomic behavior.
func AtomicSave(r *http.Request, w http.ResponseWriter) error {
	return GetRegistry(r).AtomicSave(w)
}

// AtomicSaveError wraps a preparation failure. Because no response header is
// written before the whole batch has been prepared, retrying the same
// request with corrected session values remains safe.
type AtomicSaveError struct {
	// SessionName is the registered name of the session that failed to
	// prepare.
	SessionName string
	// Err is the underlying encoding or validation error.
	Err error
}

func (e *AtomicSaveError) Error() string {
	return "sessions: atomic save failed while preparing session " +
		quoteSessionName(e.SessionName) + ": " + e.Err.Error()
}

func (e *AtomicSaveError) Unwrap() error { return e.Err }

func unsupportedAtomicError(name string, cause error) error {
	if cause == nil {
		cause = errors.New("sessions: store does not implement PreparableStore")
	}
	return &AtomicSaveError{SessionName: name, Err: cause}
}

func quoteSessionName(name string) string {
	return strconv.Quote(name)
}
