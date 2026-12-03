package scs

import "time"

// Clock is the time source used by a SessionManager for all expiry
// calculations, including the session absolute deadline, idle timeout and
// per-key expiry set with PutWithExpiry.
//
// The default clock is SystemClock, which wraps time.Now. Tests and
// applications that need deterministic time can supply their own Clock
// implementation (or a ClockFunc) via the SessionManager.Clock field.
//
// Within a single request cycle the session data captures the time returned
// by the clock once at Load; all expiry checks for that request use this
// fixed read point rather than calling the clock again, so a key cannot
// appear to expire halfway through rendering a page.
type Clock interface {
	Now() time.Time
}

// ClockFunc adapts a function returning the current time to the Clock
// interface.
//
//	clock := scs.ClockFunc(func() time.Time { return fixedNow })
//	sessionManager.Clock = clock
type ClockFunc func() time.Time

// Now calls the underlying function and returns its result.
func (f ClockFunc) Now() time.Time {
	return f()
}

// SystemClock returns the current time from time.Now. It is the default
// Clock used by New.
type SystemClock struct{}

// Now returns time.Now.
func (SystemClock) Now() time.Time {
	return time.Now()
}

// now returns the current time from the configured clock, falling back to
// time.Now when no clock is set (for example a SessionManager created as a
// zero-value struct rather than via New).
func (s *SessionManager) now() time.Time {
	if s.Clock != nil {
		return s.Clock.Now()
	}
	return time.Now()
}
