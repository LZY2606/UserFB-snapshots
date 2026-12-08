// Package crtime is a minimal stand-in for github.com/cockroachdb/crlib/crtime
// providing the monotonic time helpers used by the record package.
package crtime

import "time"

var start = time.Now()

// Mono is a monotonic time reading, relative to process start.
type Mono time.Duration

// NowMono returns the current monotonic time.
func NowMono() Mono { return Mono(time.Since(start)) }

// Elapsed returns the time elapsed since m.
func (m Mono) Elapsed() time.Duration { return time.Duration(NowMono() - m) }

// Sub returns m - other.
func (m Mono) Sub(other Mono) time.Duration { return time.Duration(m - other) }
