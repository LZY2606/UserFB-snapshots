/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"strconv"
	"strings"
	"time"
)

const (
	// DefaultMultiPendingSize is the default maximum number of events held
	// for each individual stream within one multi-stream connection.
	DefaultMultiPendingSize = 256

	// MultiControlEvent is the SSE event type carrying stream lifecycle and
	// explicit overflow-policy notifications on a multi-stream connection.
	MultiControlEvent = "sse-stream-control"

	// Control notification types.
	MultiControlStreamDropped  = "stream-dropped"
	MultiControlStreamRemoved  = "stream-removed"
	MultiControlStreamNotFound = "stream-not-found"
	MultiControlUnknown        = "unknown"

	// Explicit policy reasons.
	MultiDropReasonPendingLimit = "pending-limit-exceeded"
	MultiDropReasonStreamClosed = "stream-closed"
)

// StreamControl is a control notification about one stream multiplexed on a
// multi-stream connection. It is delivered to MultiHandler as
// MultiEvent.Control.
type StreamControl struct {
	// Type is one of the MultiControl* constants.
	Type string `json:"type"`
	// Stream is the affected source stream ID.
	Stream string `json:"stream"`
	// Reason is the explicit policy reason (for example
	// MultiDropReasonPendingLimit).
	Reason string `json:"reason,omitempty"`
	// Limit is the per-stream pending limit that was exceeded, when known.
	Limit int `json:"limit,omitempty"`
	// ID is the last original stream-local event ID accepted before the
	// stream was detached, when known.
	ID string `json:"id,omitempty"`
}

// multiControl is an internal notification pushed from a Stream sink into the
// owning multi session's control channel.
type multiControl struct {
	ctrl *StreamControl
	sink *multiSink
}

// multiSink is the per-stream delivery endpoint of one multi HTTP connection.
// The bounded queue is the per-stream pending-send limit. Enqueue from the
// Stream run loop is non-blocking so a slow consumer of one stream can never
// stall the stream's other subscribers or the session's other streams.
type multiSink struct {
	streamID string
	queue    chan *Event
	wake     chan struct{}
	controls chan<- *multiControl
	removed  chan struct{}
	startID  int

	// lastID is the original ID of the last successfully enqueued event; it
	// is only read and written by the owning Stream run goroutine.
	lastID string
}

// multiBinding ties a session to one stream/sink pair.
type multiBinding struct {
	streamID string
	stream   *Stream
	sink     *multiSink
	queue    chan *Event
	active   bool
}

// multiSession is one multi-stream HTTP connection. Its handler goroutine is
// also the single fair scheduler/writer: no goroutine is created per event.
type multiSession struct {
	server   *Server
	request  *http.Request
	writer   http.ResponseWriter
	flusher  http.Flusher
	controls chan *multiControl
	wake     chan struct{}
	bindings []*multiBinding
}

// ServeMultiHTTP serves one HTTP connection that subscribes to several streams
// at once.
//
// Streams are selected with repeated "stream" query parameters
// (?stream=a&stream=b) or a comma-separated "streams" parameter
// (?streams=a,b). Per-stream starting positions are supplied as a JSON object
// in the "cursors" parameter, for example:
//
//	GET /events/multi?stream=docs&stream=chat&cursors=%7B%22docs%22%3A%2212%22%7D
//
// Every data frame carries an explicit "stream:" field and the stream's
// original "id:" value (the two are never combined into one ID). Each stream
// has its own bounded pending queue and a round-robin fair scheduler services
// the queues, so a continuously busy stream cannot starve the others. Replay
// and live events enter the same per-stream queue and traverse the same
// scheduler.
//
// When a per-stream queue is full, the explicit overflow policy detaches only
// that stream's subscription and sends an sse-stream-control event; the HTTP
// connection and every other stream continue. Removing a stream with
// Server.RemoveStream likewise terminates only that stream's subscription.
func (s *Server) ServeMultiHTTP(w http.ResponseWriter, r *http.Request) {
	s.serveMulti(w, r)
}

// ServeMulti is an alias for ServeMultiHTTP, provided for convenience when
// registering the multi-stream entry point with a mux.
func (s *Server) ServeMulti(w http.ResponseWriter, r *http.Request) {
	s.serveMulti(w, r)
}

func (s *Server) serveMulti(w http.ResponseWriter, r *http.Request) {
	flusher, ok := w.(http.Flusher)
	if !ok {
		http.Error(w, "Streaming unsupported!", http.StatusInternalServerError)
		return
	}

	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	for k, v := range s.Headers {
		w.Header().Set(k, v)
	}

	streamIDs, err := parseMultiStreams(r)
	if err != nil {
		http.Error(w, err.Error(), http.StatusBadRequest)
		return
	}

	cursor, err := DecodeCursor(r.URL.Query().Get("cursors"))
	if err != nil {
		http.Error(w, "invalid cursors parameter: "+err.Error(), http.StatusBadRequest)
		return
	}
	for _, id := range streamIDs {
		if raw, ok := cursor.Get(id); ok && raw != "" {
			if _, err := strconv.Atoi(raw); err != nil {
				http.Error(w, "cursor for stream "+id+" must be a numeric event id", http.StatusBadRequest)
				return
			}
		}
	}

	pending := s.MultiPendingSize
	if pending <= 0 {
		pending = DefaultMultiPendingSize
	}

	sess := &multiSession{
		server:   s,
		request:  r,
		writer:   w,
		flusher:  flusher,
		controls: make(chan *multiControl, len(streamIDs)*2+8),
		wake:     make(chan struct{}, 1),
	}

	for _, id := range streamIDs {
		stream := s.getStream(id)
		if stream == nil {
			if !s.AutoStream {
				// A missing stream only affects that one requested stream;
				// report it as a control event and keep the connection.
				sess.controls <- &multiControl{ctrl: &StreamControl{
					Type:   MultiControlStreamNotFound,
					Stream: id,
					Reason: "stream-not-found",
				}}
				continue
			}
			stream = s.CreateStream(id)
		}

		startID := 0
		if raw, ok := cursor.Get(id); ok && raw != "" {
			startID, _ = strconv.Atoi(raw)
		}

		queue := make(chan *Event, pending)
		sink := &multiSink{
			streamID: id,
			queue:    queue,
			wake:     sess.wake,
			controls: sess.controls,
			removed:  make(chan struct{}),
			startID:  startID,
		}
		binding := &multiBinding{
			streamID: id,
			stream:   stream,
			sink:     sink,
			queue:    queue,
			active:   true,
		}
		sess.bindings = append(sess.bindings, binding)
		stream.registerMultiSink(sink)
	}

	w.WriteHeader(http.StatusOK)
	flusher.Flush()

	sess.run()
	sess.close()
}

// parseMultiStreams extracts the requested stream IDs from the repeated
// "stream" parameter and/or the comma-separated "streams" parameter. Order is
// preserved and duplicates are removed.
func parseMultiStreams(r *http.Request) ([]string, error) {
	query := r.URL.Query()
	ids := make([]string, 0)
	seen := make(map[string]bool)
	add := func(raw string) {
		id := strings.TrimSpace(raw)
		if id == "" || seen[id] {
			return
		}
		seen[id] = true
		ids = append(ids, id)
	}

	for _, v := range query["stream"] {
		add(v)
	}
	if raw := query.Get("streams"); raw != "" {
		for _, part := range strings.Split(raw, ",") {
			add(part)
		}
	}

	if len(ids) == 0 {
		return nil, errors.New("please specify at least one stream via stream=id (repeated) or streams=a,b")
	}
	return ids, nil
}

// isMultiStreamRequest reports whether a classic ServeHTTP request should be
// handled by the multi-stream entry. It only matches the new multi protocol
// parameters, so every existing single-stream request keeps its old path.
func isMultiStreamRequest(r *http.Request) bool {
	query := r.URL.Query()
	return query.Get("multi") == "1" ||
		query.Get("streams") != "" ||
		len(query["stream"]) > 1
}

// run is the fair scheduler/writer loop for the connection. Each scan visits
// every active binding once and sends at most one event per binding, starting
// after the last serviced position; this round-robin turn guarantees that a
// stream with a full queue cannot monopolize the connection. Within a stream
// the single FIFO queue preserves that stream's event order.
func (sess *multiSession) run() {
	rr := 0
	for {
		if !sess.drainControls() {
			return
		}

		start := rr
		progressed := false
		n := len(sess.bindings)
		for i := 0; i < n; i++ {
			idx := (start + i) % n
			binding := sess.bindings[idx]
			if !binding.active {
				continue
			}
			select {
			case ev := <-binding.queue:
				if !sess.writeData(binding, ev) {
					return
				}
				rr = (idx + 1) % n
				progressed = true
			default:
				// No event ready for this stream right now; give the next
				// stream its turn.
			}
		}

		if progressed {
			continue
		}

		// All per-stream queues are empty; wait for new enqueues, control
		// notifications, or client cancellation.
		select {
		case <-sess.wake:
		case control := <-sess.controls:
			if !sess.handleControl(control) {
				return
			}
		case <-sess.request.Context().Done():
			return
		}
	}
}

// drainControls processes every control notification currently queued.
func (sess *multiSession) drainControls() bool {
	for {
		select {
		case control := <-sess.controls:
			if !sess.handleControl(control) {
				return false
			}
		default:
			return true
		}
	}
}

// handleControl writes a control frame and, when it belongs to a sink, removes
// that stream's binding from the scheduler. Other bindings are untouched.
func (sess *multiSession) handleControl(control *multiControl) bool {
	if control.ctrl != nil {
		if !sess.writeControl(control.ctrl) {
			return false
		}
	}
	if control.sink != nil {
		for i, binding := range sess.bindings {
			if binding.sink == control.sink {
				binding.active = false
				sess.bindings = append(sess.bindings[:i], sess.bindings[i+1:]...)
				break
			}
		}
	}
	return true
}

// close deregisters every binding still owned by this session. Detached
// bindings (overflow or stream removal) were already removed by the Stream run
// loop and are no longer in sess.bindings.
func (sess *multiSession) close() {
	for _, binding := range sess.bindings {
		if binding.sink != nil && binding.stream != nil {
			binding.stream.deregisterMultiSink(binding.sink)
		}
	}
}

func (sess *multiSession) writeData(binding *multiBinding, ev *Event) bool {
	// Respect EventTTL exactly like the single-stream handler.
	if sess.server.EventTTL != 0 && time.Now().After(ev.timestamp.Add(sess.server.EventTTL)) {
		return true
	}
	if err := writeMultiFrame(sess.writer, sess.server, binding.streamID, ev); err != nil {
		return false
	}
	sess.flusher.Flush()
	return true
}

func (sess *multiSession) writeControl(control *StreamControl) bool {
	data, err := json.Marshal(control)
	if err != nil {
		// A control frame that cannot be encoded must not kill the
		// connection; the policy state has already been applied.
		return true
	}
	ev := &Event{Event: []byte(MultiControlEvent), Data: data}
	// Apply the server's configured data encoding (e.g. base64) so the
	// client's decoder treats control and data frames consistently.
	ev = sess.server.process(ev)
	if err := writeMultiFrame(sess.writer, sess.server, control.Stream, ev); err != nil {
		return false
	}
	sess.flusher.Flush()
	return true
}

// writeMultiFrame writes one SSE frame for a multi-stream event. The source
// stream is emitted as an explicit "stream:" field and the event's original
// ID is emitted unchanged as "id:"; the two values are kept as separate fields
// and are never combined.
func writeMultiFrame(w io.Writer, s *Server, streamID string, ev *Event) error {
	if len(ev.Data) == 0 && len(ev.Comment) == 0 {
		return nil
	}

	if streamID != "" {
		if _, err := fmt.Fprintf(w, "stream: %s\n", streamID); err != nil {
			return err
		}
	}
	if len(ev.ID) > 0 {
		if _, err := fmt.Fprintf(w, "id: %s\n", ev.ID); err != nil {
			return err
		}
	}

	if len(ev.Data) > 0 {
		if s.SplitData {
			parts := bytes.Split(ev.Data, []byte("\n"))
			for i := range parts {
				if _, err := fmt.Fprintf(w, "data: %s\n", parts[i]); err != nil {
					return err
				}
			}
		} else if bytes.HasPrefix(ev.Data, []byte(":")) {
			if _, err := fmt.Fprintf(w, "%s\n", ev.Data); err != nil {
				return err
			}
		} else {
			if _, err := fmt.Fprintf(w, "data: %s\n", ev.Data); err != nil {
				return err
			}
		}

		if len(ev.Event) > 0 {
			if _, err := fmt.Fprintf(w, "event: %s\n", ev.Event); err != nil {
				return err
			}
		}
		if len(ev.Retry) > 0 {
			if _, err := fmt.Fprintf(w, "retry: %s\n", ev.Retry); err != nil {
				return err
			}
		}
	}

	if len(ev.Comment) > 0 {
		if _, err := fmt.Fprintf(w, ": %s\n", ev.Comment); err != nil {
			return err
		}
	}

	_, err := fmt.Fprint(w, "\n")
	return err
}
