// Copyright (c) 2021 VMware, Inc. or its affiliates. All Rights Reserved.
// Copyright (c) 2012-2021, Sean Treadway, SoundCloud Ltd.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package amqp091

// bodyEagerLimit is the largest peer-declared content body length for which
// the client allocates the complete body buffer up front, in one allocation
// of exactly the declared size. The large-message performance envelope
// (64 KiB to 1 MiB, carried in frames of the negotiated maximum) sits inside
// this range, so every body byte is read directly into the buffer that becomes
// Delivery.Body: there are no per-frame body allocations, copies or growth
// reallocations on the measured path.
const bodyEagerLimit = 1 << 20

// bodyLazyInitialCap is the starting capacity of the grow-as-data-arrives
// buffer used when the content header declares a body larger than
// bodyEagerLimit. A fabricated huge length followed by only a few frames of
// data therefore only allocates for bytes actually received.
const bodyLazyInitialCap = 64 * 1024

// bodyAssembly owns the contiguous buffer a content body is assembled into.
// The frame reader writes each body-frame payload directly into the region
// returned by next, so the buffer handed to the delivery is the only body
// storage the message ever has.
//
// It is used exclusively by the connection reader goroutine through the
// channel frame state machine.
type bodyAssembly struct {
	// buf[:len(buf)] holds the body bytes received so far.
	buf []byte
	// size is the body length declared in the content header; it selects the
	// allocation strategy at construction time.
	size uint64
}

// newBodyAssembly prepares the destination for a content body whose declared
// length is size.
func newBodyAssembly(size uint64) *bodyAssembly {
	if size <= bodyEagerLimit {
		// Exact-size backing array: the total of the body frames is the
		// declared size for a well-formed message, so next never grows it.
		return &bodyAssembly{buf: make([]byte, 0, int(size)), size: size}
	}
	// The declared length is too large to trust as an allocation hint (it may
	// be a lie). Grow only as frame payloads arrive.
	return &bodyAssembly{buf: make([]byte, 0, bodyLazyInitialCap), size: size}
}

// next reserves and returns an n-byte destination at the current end of the
// assembled body, growing the backing array when necessary. The returned slice
// is valid until the assembly is complete; the frame reader fills it in place.
func (a *bodyAssembly) next(n int) []byte {
	if n < 0 {
		panic("bodyAssembly.next: negative length")
	}
	if cap(a.buf)-len(a.buf) < n {
		need := len(a.buf) + n
		newCap := cap(a.buf)
		if newCap < bodyLazyInitialCap {
			newCap = bodyLazyInitialCap
		}
		for newCap < need {
			if doubled := newCap * 2; doubled > newCap && doubled >= need {
				newCap = doubled
				break
			}
			newCap = need
		}
		grown := make([]byte, len(a.buf), newCap)
		copy(grown, a.buf)
		a.buf = grown
	}
	start := len(a.buf)
	a.buf = a.buf[:start+n]
	return a.buf[start : start+n]
}

// bytes returns the assembled body. The caller owns the returned slice, which
// becomes Delivery.Body and is never mutated by the client afterwards.
func (a *bodyAssembly) bytes() []byte {
	return a.buf
}

// received reports how many body bytes have been filled.
func (a *bodyAssembly) received() int {
	return len(a.buf)
}
