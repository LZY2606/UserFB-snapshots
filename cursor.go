/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"encoding/json"
	"sync"
)

// Cursor holds the per-stream positions of a multi-stream subscription.
//
// A multi-stream connection multiplexes several independent streams, and
// every stream keeps its own stream-local event IDs (the SSE "id:" field).
// A Cursor records the last seen original event ID for each stream
// separately. Stream IDs and event IDs are never concatenated into one
// identifier, so boundaries stay unambiguous even when two streams happen
// to use the same numeric ID.
type Cursor struct {
	mu  sync.RWMutex
	ids map[string]string
}

// NewCursor returns an empty Cursor.
func NewCursor() *Cursor {
	return &Cursor{ids: make(map[string]string)}
}

// Set records the last seen original event ID for a stream.
func (c *Cursor) Set(stream, id string) {
	if c == nil {
		return
	}
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.ids == nil {
		c.ids = make(map[string]string)
	}
	c.ids[stream] = id
}

// Get returns the last recorded original event ID for a stream.
func (c *Cursor) Get(stream string) (string, bool) {
	if c == nil {
		return "", false
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	id, ok := c.ids[stream]
	return id, ok
}

// Len returns the number of streams tracked by the cursor.
func (c *Cursor) Len() int {
	if c == nil {
		return 0
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.ids)
}

// Snapshot returns a copy of the stream -> original-event-ID map.
func (c *Cursor) Snapshot() map[string]string {
	if c == nil {
		return map[string]string{}
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	out := make(map[string]string, len(c.ids))
	for stream, id := range c.ids {
		out[stream] = id
	}
	return out
}

// Encode serializes the cursor as a JSON object mapping stream IDs to their
// last event IDs. The result is placed in the "cursors" query parameter,
// which the HTTP layer escapes.
func (c *Cursor) Encode() string {
	if c == nil || c.Len() == 0 {
		return ""
	}
	raw, err := json.Marshal(c.Snapshot())
	if err != nil {
		return ""
	}
	return string(raw)
}

// DecodeCursor parses a cursor previously produced by Encode. An empty raw
// value yields an empty cursor.
func DecodeCursor(raw string) (*Cursor, error) {
	c := NewCursor()
	if raw == "" {
		return c, nil
	}
	if err := json.Unmarshal([]byte(raw), &c.ids); err != nil {
		return nil, err
	}
	if c.ids == nil {
		c.ids = make(map[string]string)
	}
	return c, nil
}
