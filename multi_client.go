/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"

	"gopkg.in/cenkalti/backoff.v1"
)

// MultiHandler handles a data event or a stream control notification received
// on a multi-stream subscription.
type MultiHandler func(*MultiEvent)

// MultiEvent is one message from a multi-stream connection.
//
// For data events Stream is the explicit source stream ID and Event.ID is the
// original stream-local event ID; the two are independent fields. For control
// notifications Control is non-nil and describes the affected stream and the
// policy/lifecycle reason.
type MultiEvent struct {
	// Stream is the explicit source stream ID.
	Stream string
	// Event is the parsed SSE event. Event.ID holds the original event ID
	// assigned by the source stream (never a stream/id concatenation).
	Event *Event
	// Control is set for sse-stream-control notifications.
	Control *StreamControl
}

// SubscribeMulti subscribes to several streams over a single HTTP connection
// using the client URL as the multi-stream endpoint (for example
// http://host/events/multi, or the classic /events handler which detects the
// multi protocol). The cursor tracks per-stream original IDs and is updated
// as events arrive; pass a non-nil cursor to resume each stream from its last
// position on (re)connection.
//
// This call blocks until the subscription ends (context cancellation, server
// close, or a fatal error after reconnect retries). Run it in a goroutine like
// Subscribe.
func (c *Client) SubscribeMulti(streams []string, cursor *Cursor, handler MultiHandler) error {
	return c.SubscribeMultiWithContext(context.Background(), streams, cursor, handler)
}

// SubscribeMultiWithContext is SubscribeMulti with a context. Canceling the
// context closes the underlying request and releases the connection and all
// per-stream subscriptions.
func (c *Client) SubscribeMultiWithContext(ctx context.Context, streams []string, cursor *Cursor, handler MultiHandler) error {
	if len(streams) == 0 {
		return errors.New("sse: SubscribeMulti requires at least one stream")
	}
	if handler == nil {
		return errors.New("sse: SubscribeMulti requires a handler")
	}
	if cursor == nil {
		cursor = NewCursor()
	}

	operation := func() error {
		resp, err := c.requestMulti(ctx, streams, cursor)
		if err != nil {
			return err
		}
		if c.ResponseValidator != nil {
			if err := c.ResponseValidator(c, resp); err != nil {
				resp.Body.Close()
				return err
			}
		} else if resp.StatusCode != http.StatusOK {
			resp.Body.Close()
			return fmt.Errorf("could not connect to multi stream: %s", http.StatusText(resp.StatusCode))
		}
		defer resp.Body.Close()

		reader := NewEventStreamReader(resp.Body, c.maxBufferSize)
		eventChan, errorChan := c.startMultiReadLoop(reader)

		for {
			select {
			case err = <-errorChan:
				return err
			case msg := <-eventChan:
				handler(c.toMultiEvent(msg, cursor))
			}
		}
	}

	// Reuse the same reconnect strategy semantics as the single-stream API.
	var err error
	if c.ReconnectStrategy != nil {
		err = backoff.RetryNotify(operation, c.ReconnectStrategy, c.ReconnectNotify)
	} else {
		err = backoff.RetryNotify(operation, backoff.NewExponentialBackOff(), c.ReconnectNotify)
	}
	return err
}

// requestMulti builds the multi-stream HTTP request. Stream IDs are sent as
// repeated "stream" query parameters and the cursor as an explicit JSON
// "cursors" parameter, so per-stream IDs never need boundary guessing.
func (c *Client) requestMulti(ctx context.Context, streams []string, cursor *Cursor) (*http.Response, error) {
	req, err := http.NewRequest("GET", c.URL, nil)
	if err != nil {
		return nil, err
	}
	req = req.WithContext(ctx)

	query := req.URL.Query()
	query.Set("multi", "1")
	for _, stream := range streams {
		query.Add("stream", stream)
	}
	if encoded := cursor.Encode(); encoded != "" {
		query.Set("cursors", encoded)
	}
	req.URL.RawQuery = query.Encode()

	req.Header.Set("Cache-Control", "no-cache")
	req.Header.Set("Accept", "text/event-stream")
	req.Header.Set("Connection", "keep-alive")

	for k, v := range c.Headers {
		req.Header.Set(k, v)
	}

	return c.Connection.Do(req)
}

// startMultiReadLoop starts exactly one reader goroutine per connection
// attempt; events are handed to the caller over an unbuffered channel so
// handler backpressure is propagated and no goroutine is created per event.
func (c *Client) startMultiReadLoop(reader *EventStreamReader) (chan *Event, chan error) {
	outCh := make(chan *Event)
	erChan := make(chan error)
	go c.multiReadLoop(reader, outCh, erChan)
	return outCh, erChan
}

func (c *Client) multiReadLoop(reader *EventStreamReader, outCh chan *Event, erChan chan error) {
	connected := false
	for {
		// Read each new event block and process the type of event
		event, err := reader.ReadEvent()
		if err != nil {
			if err == io.EOF {
				erChan <- nil
				return
			}
			if c.disconnectcb != nil {
				c.Connected = false
				c.disconnectcb(c)
			}
			erChan <- err
			return
		}

		if !connected && c.connectedcb != nil {
			connected = true
			c.Connected = true
			c.connectedcb(c)
		}

		// If we get an error, ignore it.
		msg, err := c.processEvent(event)
		if err == nil && msg.hasContent() {
			outCh <- msg
		}
	}
}

// toMultiEvent converts a parsed wire event into the public MultiEvent shape,
// updating the cursor for data events. Control frames are decoded into
// StreamControl and do not advance the cursor.
func (c *Client) toMultiEvent(msg *Event, cursor *Cursor) *MultiEvent {
	stream := string(msg.Stream)

	if bytes.Equal(msg.Event, []byte(MultiControlEvent)) {
		control := &StreamControl{Type: MultiControlUnknown}
		if len(msg.Data) > 0 {
			// Data may have been base64-decoded by processEvent when the
			// client opted into EncodingBase64.
			if err := json.Unmarshal(msg.Data, control); err != nil {
				control = &StreamControl{Type: MultiControlUnknown, Stream: stream}
			}
		}
		if control.Stream == "" {
			control.Stream = stream
		}
		if control.Type == "" {
			control.Type = MultiControlUnknown
		}
		return &MultiEvent{Stream: control.Stream, Event: msg, Control: control}
	}

	if len(msg.ID) > 0 && cursor != nil {
		cursor.Set(stream, string(msg.ID))
	}
	return &MultiEvent{Stream: stream, Event: msg}
}
