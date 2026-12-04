// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"errors"
	"sync"
	"time"

	"github.com/pion/interceptor/internal/cc"
)

// ErrSendSideBWENowNil is returned by SendSideBWENow when the provided clock
// function is nil.
var ErrSendSideBWENowNil = errors.New("SendSideBWENow requires a non-nil time function")

// applicationLimiter tracks the explicit application-limited phase of a
// SendSideBWE.
//
// A phase is identified by a monotonic epoch. The epoch starts at zero for the
// default unrestricted phase and advances only when the Limited value actually
// changes; setting the same value again keeps the current phase. The phase is
// snapshotted per outgoing packet immediately before the wrapped writer is
// entered and is then carried with the packet through feedback mapping and the
// control chain, so asynchronous feedback can never be relabeled against the
// current switch value.
type applicationLimiter struct {
	lock    sync.RWMutex
	limited bool
	epoch   uint64
}

// snapshot returns the phase the next packet started by the wrapped writer
// must be attributed to. The read lock is released before the caller invokes
// the underlying writer or any callback.
func (l *applicationLimiter) snapshot() cc.ApplicationPhase {
	l.lock.RLock()
	defer l.lock.RUnlock()

	return cc.ApplicationPhase{Limited: l.limited, Epoch: l.epoch}
}

// current reports the current limited flag.
func (l *applicationLimiter) current() bool {
	l.lock.RLock()
	defer l.lock.RUnlock()

	return l.limited
}

// set changes the limited flag. It returns the phase established by the call
// and whether the value actually changed (and therefore a new phase was
// created).
func (l *applicationLimiter) set(limited bool) (cc.ApplicationPhase, bool) {
	l.lock.Lock()
	defer l.lock.Unlock()

	if l.limited == limited {
		return cc.ApplicationPhase{Limited: l.limited, Epoch: l.epoch}, false
	}

	l.limited = limited
	l.epoch++

	return cc.ApplicationPhase{Limited: limited, Epoch: l.epoch}, true
}

// SendSideBWENow sets the clock source used by the estimator for send and
// feedback entry timestamps and by the loss and rate controllers. The default
// is time.Now. Passing nil returns ErrSendSideBWENowNil from NewSendSideBWE.
func SendSideBWENow(now func() time.Time) Option {
	return func(e *SendSideBWE) error {
		if now == nil {
			return ErrSendSideBWENowNil
		}
		e.nowFn = now

		return nil
	}
}

// SetApplicationLimited tells the estimator that the application is currently
// handing it less media than usual (for example because the encoder lowered its
// frame rate or paused). GCC must not interpret the reduced send rate as room
// to raise the send target: samples produced by a limited phase can only hold
// or lower the delay and loss candidates; overload and loss-driven decreases
// are still applied.
//
// The default state is unrestricted (false). Setting the same value again is a
// no-op and does not establish a new phase. After Close, SetApplicationLimited
// returns ErrSendSideBWEClosed.
//
// The method is safe to call from a writer or bitrate-change callback.
func (e *SendSideBWE) SetApplicationLimited(limited bool) error {
	e.closeLock.RLock()
	defer e.closeLock.RUnlock()

	if e.isClosed() {
		return ErrSendSideBWEClosed
	}

	e.app.set(limited)

	return nil
}

// ApplicationLimited reports whether the estimator is currently in an
// application-limited phase.
func (e *SendSideBWE) ApplicationLimited() bool {
	return e.app.current()
}
