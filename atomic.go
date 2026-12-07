// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

import (
	"fmt"
	"net/http"
	"sort"
)

// PreparableStore is implemented by stores that can encode a session without
// causing any external side effect, so that a group of sessions can be saved
// atomically: every session is prepared first and the response is only
// touched once all of them succeeded.
//
// PrepareSave must validate the session (cookie name, options and values)
// and return the cookie that would be written by Save, without writing to
// the ResponseWriter, the filesystem, the network or any other external
// state. CookieStore implements this interface.
type PreparableStore interface {
	Store
	// PrepareSave encodes the session and returns the resulting cookie.
	// It must not mutate any external state.
	PrepareSave(r *http.Request, s *Session) (*http.Cookie, error)
}

// SaveAll atomically saves the given sessions to the response.
//
// Every session is encoded first; only when all of them succeed are the
// Set-Cookie headers appended to w. If any session holds a value that cannot
// be encoded, has an invalid cookie name or invalid options, or is registered
// with a store that does not implement PreparableStore, an error is returned
// and w is left completely untouched: no partial Set-Cookie header is ever
// emitted and no store Save method is called.
//
// Flash batches previously read through Session.ViewFlashes are dequeued as
// part of the save. On failure the session values are restored, so a retry
// within the same request still sees the original batch; on success the
// viewed batches are gone while flashes appended after the view was taken
// are kept for the next request.
func SaveAll(r *http.Request, w http.ResponseWriter, sessions ...*Session) error {
	// First pass: make sure every session can be prepared atomically before
	// touching any store, so unsupported stores fail before any Store method
	// is invoked.
	for _, session := range sessions {
		if session == nil {
			return fmt.Errorf("sessions: cannot atomically save a nil session")
		}
		if session.store == nil {
			return fmt.Errorf("sessions: missing store for session %q",
				session.name)
		}
		if _, ok := session.store.(PreparableStore); !ok {
			return fmt.Errorf("sessions: store %T does not support atomic save",
				session.store)
		}
	}

	// Second pass: dequeue viewed flashes and encode. Nothing here may have
	// external side effects; session value mutations are rolled back on
	// failure.
	cookies := make([]*http.Cookie, 0, len(sessions))
	restores := make([]func(), 0, len(sessions))
	for _, session := range sessions {
		restores = append(restores, session.dequeueViewedFlashes())
		cookie, err := session.store.(PreparableStore).PrepareSave(r, session)
		if err != nil {
			for _, restore := range restores {
				restore()
			}
			return fmt.Errorf("sessions: error preparing session %q -- %v",
				session.name, err)
		}
		cookies = append(cookies, cookie)
	}

	// Commit: everything encoded successfully, write the cookies now.
	for _, cookie := range cookies {
		http.SetCookie(w, cookie)
	}
	for _, session := range sessions {
		session.commitViewedFlashes()
	}
	return nil
}

// SaveAtomic atomically saves all sessions registered for the current
// request. See SaveAll for the atomicity guarantees.
func (s *Registry) SaveAtomic(w http.ResponseWriter) error {
	names := make([]string, 0, len(s.sessions))
	for name := range s.sessions {
		names = append(names, name)
	}
	sort.Strings(names)
	sessions := make([]*Session, 0, len(names))
	for _, name := range names {
		sessions = append(sessions, s.sessions[name].s)
	}
	return SaveAll(s.request, w, sessions...)
}

// SaveAtomic atomically saves all sessions used during the current request.
// See SaveAll for the atomicity guarantees.
func SaveAtomic(r *http.Request, w http.ResponseWriter) error {
	return GetRegistry(r).SaveAtomic(w)
}
