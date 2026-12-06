// Copyright 2012 The Gorilla Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package sessions

// FlashView is a confirmable view over the flash messages of one session and
// one flash key.
//
// Obtain it with Session.FlashView. The first call dequeues the current
// flashes for the key; every later call for the same key returns the same
// view instead of dequeuing again. The dequeued flashes are held by the view
// and stay readable until the view is confirmed, so a request can read its
// flashes, attempt an atomic save, and -- if preparation fails and the save
// is retried -- read the exact same batch again.
//
// Flashes added with Session.AddFlash after the view was taken are not part
// of the view. They remain stored under the flash key and survive a
// successful save, so they are delivered to the next request rather than
// being consumed together with the dequeued batch.
type FlashView struct {
	session *Session
	key     string
	flashes []interface{}

	// confirmed is set by Confirm, and by the atomic save once every
	// session of a batch has been committed successfully.
	confirmed bool
}

// FlashView returns a confirmable view over the session's flash messages.
//
// A single variadic argument is accepted, and it is optional: it defines the
// flash key. If not defined "_flash" is used by default.
//
// Repeated calls with the same key during one request return the same view;
// the underlying flashes are dequeued only once.
func (s *Session) FlashView(vars ...string) *FlashView {
	key := flashesKey
	if len(vars) > 0 {
		key = vars[0]
	}
	if s.flashViews == nil {
		s.flashViews = make(map[string]*FlashView)
	}
	if view, ok := s.flashViews[key]; ok {
		return view
	}
	view := &FlashView{session: s, key: key}
	if v, ok := s.Values[key]; ok {
		// Dequeue once: the batch now lives in the view, and flashes added
		// afterwards start a fresh slice under the same key.
		delete(s.Values, key)
		if flashes, ok := v.([]interface{}); ok {
			view.flashes = flashes
		}
	}
	s.flashViews[key] = view
	return view
}

// Flashes returns the dequeued flash batch. Repeated calls return the same
// slice; reading it never dequeues anything again.
func (v *FlashView) Flashes() []interface{} {
	if v == nil {
		return nil
	}
	return v.flashes
}

// Confirm marks the dequeued batch as consumed and detaches the view from
// the session. It is idempotent: confirming an already confirmed, or an
// empty, view is a no-op.
//
// Application code normally does not need to call Confirm directly: a
// successful atomic save confirms every view involved in the batch. Calling
// it manually is appropriate when the flashes were read but no save is
// intended.
func (v *FlashView) Confirm() {
	if v == nil || v.confirmed {
		return
	}
	v.confirmed = true
	if v.session != nil && v.session.flashViews != nil {
		// Only detach when the registry still points at this exact view; a
		// later view for the same key must not be removed by mistake.
		if current := v.session.flashViews[v.key]; current == v {
			delete(v.session.flashViews, v.key)
		}
	}
	v.session = nil
}

// confirmFlashViews is called after a batch has been committed atomically.
// The dequeued batches are gone from the session values by construction, so
// the encoded cookies no longer contain them; confirming only releases the
// in-request bookkeeping.
func (s *Session) confirmFlashViews() {
	if len(s.flashViews) == 0 {
		return
	}
	for _, view := range s.flashViews {
		view.confirmed = true
		view.session = nil
	}
	s.flashViews = nil
}
