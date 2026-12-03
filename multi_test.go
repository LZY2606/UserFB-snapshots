/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"runtime"
	"strconv"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"

	"gopkg.in/cenkalti/backoff.v1"
)

// frameRecorder is an http.ResponseWriter + http.Flusher that records the SSE
// byte stream and counts frames (one Flush per emitted frame). It never binds
// a socket, which lets the handler and scheduler be exercised in sandboxes
// where listen(2) is disabled.
type frameRecorder struct {
	mu       sync.Mutex
	header   http.Header
	buf      bytes.Buffer
	flushes  int64
	gate     chan struct{}
	gateOnce sync.Once
}

func newFrameRecorder() *frameRecorder {
	return &frameRecorder{header: make(http.Header)}
}

func (r *frameRecorder) Header() http.Header { return r.header }

func (r *frameRecorder) WriteHeader(int) {}

func (r *frameRecorder) Write(p []byte) (int, error) {
	if r.gate != nil {
		<-r.gate
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.buf.Write(p)
}

func (r *frameRecorder) Flush() { atomic.AddInt64(&r.flushes, 1) }

func (r *frameRecorder) flushCount() int64 { return atomic.LoadInt64(&r.flushes) }

func (r *frameRecorder) snapshot() []byte {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.buf.Bytes()
}

// holdWrites blocks every Write until releaseWrites is called, simulating a
// slow consumer at the connection writer.
func (r *frameRecorder) holdWrites() {
	r.gate = make(chan struct{})
}

func (r *frameRecorder) releaseWrites() {
	r.gateOnce.Do(func() { close(r.gate) })
}

func waitUntil(t *testing.T, timeout time.Duration, cond func() bool, msg string) {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if cond() {
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
	if !cond() {
		t.Fatalf("timed out waiting for: %s", msg)
	}
}

func stackContains(needle string) bool {
	buf := make([]byte, 4<<20)
	n := runtime.Stack(buf, true)
	return bytes.Contains(buf[:n], []byte(needle))
}

// parseRecordedFrames decodes every complete SSE event block in the recorder.
func parseRecordedFrames(t *testing.T, rec *frameRecorder) []*Event {
	t.Helper()
	reader := NewEventStreamReader(bytes.NewReader(rec.snapshot()), 1<<20)
	parser := NewClient("")
	var events []*Event
	for {
		block, err := reader.ReadEvent()
		if err == io.EOF {
			break
		}
		require.NoError(t, err)
		ev, perr := parser.processEvent(block)
		require.NoError(t, perr)
		events = append(events, ev)
	}
	return events
}

func recordedControls(t *testing.T, events []*Event) []*StreamControl {
	t.Helper()
	var controls []*StreamControl
	for _, ev := range events {
		if bytes.Equal(ev.Event, []byte(MultiControlEvent)) {
			ctrl := &StreamControl{}
			require.NoError(t, json.Unmarshal(ev.Data, ctrl))
			controls = append(controls, ctrl)
		}
	}
	return controls
}

func dataEventsByStream(events []*Event) map[string][]*Event {
	out := make(map[string][]*Event)
	for _, ev := range events {
		if bytes.Equal(ev.Event, []byte(MultiControlEvent)) {
			continue
		}
		out[string(ev.Stream)] = append(out[string(ev.Stream)], ev)
	}
	return out
}

func TestCursorEncodeDecode(t *testing.T) {
	c := NewCursor()
	assert.Equal(t, "", c.Encode())

	c.Set("hot-a", "0")
	c.Set("hot-b", "12")
	c.Set("sparse", "")

	encoded := c.Encode()
	assert.Contains(t, encoded, `"hot-a":"0"`)
	assert.Contains(t, encoded, `"hot-b":"12"`)

	decoded, err := DecodeCursor(encoded)
	require.NoError(t, err)
	id, ok := decoded.Get("hot-a")
	require.True(t, ok)
	assert.Equal(t, "0", id)
	id, ok = decoded.Get("hot-b")
	require.True(t, ok)
	assert.Equal(t, "12", id)
	_, ok = decoded.Get("missing")
	assert.False(t, ok)

	empty, err := DecodeCursor("")
	require.NoError(t, err)
	assert.Equal(t, 0, empty.Len())

	_, err = DecodeCursor("{not json")
	assert.Error(t, err)

	var nilCursor *Cursor
	assert.Equal(t, "", nilCursor.Encode())
	nilCursor.Set("x", "1") // must not panic
}

func TestParseMultiStreams(t *testing.T) {
	req := httptest.NewRequest("GET", "/multi?stream=a&stream=b&stream=a&streams=c,d,,b", nil)
	ids, err := parseMultiStreams(req)
	require.NoError(t, err)
	assert.Equal(t, []string{"a", "b", "c", "d"}, ids)

	req = httptest.NewRequest("GET", "/multi?streams=one,two", nil)
	ids, err = parseMultiStreams(req)
	require.NoError(t, err)
	assert.Equal(t, []string{"one", "two"}, ids)

	req = httptest.NewRequest("GET", "/multi", nil)
	_, err = parseMultiStreams(req)
	assert.Error(t, err)

	assert.True(t, isMultiStreamRequest(httptest.NewRequest("GET", "/events?stream=a&stream=b", nil)))
	assert.True(t, isMultiStreamRequest(httptest.NewRequest("GET", "/events?streams=a", nil)))
	assert.True(t, isMultiStreamRequest(httptest.NewRequest("GET", "/events?multi=1&stream=a", nil)))
	assert.False(t, isMultiStreamRequest(httptest.NewRequest("GET", "/events?stream=a", nil)))
}

func TestMultiFrameCarriesStreamAndOriginalID(t *testing.T) {
	var buf bytes.Buffer
	s := New()
	ev := &Event{ID: []byte("7"), Data: []byte("hello"), Event: []byte("update")}
	require.NoError(t, writeMultiFrame(&buf, s, "docs", ev))

	want := "stream: docs\nid: 7\ndata: hello\nevent: update\n\n"
	assert.Equal(t, want, buf.String())
	// The boundary-safe contract: the wire has two separate fields and the
	// raw frame never concatenates stream and id into one identifier.
	assert.Contains(t, buf.String(), "stream: docs\n")
	assert.Contains(t, buf.String(), "id: 7\n")
	assert.NotContains(t, buf.String(), "docs:7")
	assert.NotContains(t, buf.String(), "docs-7")

	parsed, err := NewClient("").processEvent(buf.Bytes())
	require.NoError(t, err)
	assert.Equal(t, "docs", string(parsed.Stream))
	assert.Equal(t, "7", string(parsed.ID))
	assert.Equal(t, "hello", string(parsed.Data))
	assert.Equal(t, "update", string(parsed.Event))
}

// TestMultiSchedulerRoundRobinFairness proves at the scheduler level that a
// stream with a deep backlog cannot starve a stream with a single pending
// event: the occasional stream's frame is the second frame on the wire.
func TestMultiSchedulerRoundRobinFairness(t *testing.T) {
	s := New()
	rec := newFrameRecorder()
	ctx, cancel := context.WithCancel(context.Background())
	req := httptest.NewRequest("GET", "/multi", nil).WithContext(ctx)

	sess := &multiSession{
		server:   s,
		request:  req,
		writer:   rec,
		flusher:  rec,
		controls: make(chan *multiControl, 8),
		wake:     make(chan struct{}, 1),
	}
	queueA := make(chan *Event, 16)
	queueB := make(chan *Event, 16)
	for i := 0; i < 10; i++ {
		queueA <- &Event{ID: []byte(strconv.Itoa(i)), Data: []byte(fmt.Sprintf("a%d", i))}
	}
	queueB <- &Event{ID: []byte("0"), Data: []byte("b0")}
	sess.bindings = []*multiBinding{
		{streamID: "hot", queue: queueA, active: true},
		{streamID: "sparse", queue: queueB, active: true},
	}

	runDone := make(chan struct{})
	go func() { defer close(runDone); sess.run() }()

	waitUntil(t, time.Second, func() bool { return rec.flushCount() >= 11 }, "11 frames flushed")
	cancel()
	select {
	case <-runDone:
	case <-time.After(time.Second):
		t.Fatal("scheduler did not stop after context cancel")
	}

	frames := parseRecordedFrames(t, rec)
	require.Len(t, frames, 11)
	assert.Equal(t, "hot", string(frames[0].Stream))
	assert.Equal(t, "sparse", string(frames[1].Stream), "sparse event must be serviced in the first round")

	byStream := dataEventsByStream(frames)
	require.Len(t, byStream["hot"], 10)
	require.Len(t, byStream["sparse"], 1)
	for i, ev := range byStream["hot"] {
		assert.Equal(t, strconv.Itoa(i), string(ev.ID), "hot stream order preserved")
	}
	assert.Equal(t, "0", string(byStream["sparse"][0].ID))
}

// TestMultiControlledScenario arranges the requested controlled workload:
// two hot streams, one occasional stream, and one stream that is removed at
// runtime. It runs the real Server + HTTP handler in-process (no socket bind)
// and verifies per-stream cursors/replay, explicit stream+ID tagging,
// fairness interleaving, the removed-stream control, and full release after
// cancellation.
func TestMultiControlledScenario(t *testing.T) {
	s := New()
	s.MultiPendingSize = 128
	defer s.Close()

	rec := newFrameRecorder()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	q := url.Values{}
	streamIDs := []string{"hot-a", "hot-b", "sparse", "doomed"}
	for _, id := range streamIDs {
		q.Add("stream", id)
	}
	cursor := NewCursor()
	cursor.Set("hot-a", "0") // replay both seeded events (IDs 0,1)
	cursor.Set("hot-b", "1") // replay only ID >= 1
	cursor.Set("sparse", "") // no cursor -> replay all
	cursor.Set("doomed", "1")
	q.Set("cursors", cursor.Encode())
	req := httptest.NewRequest("GET", "/events/multi?"+q.Encode(), nil).WithContext(ctx)

	for _, id := range streamIDs {
		s.CreateStream(id)
		for i := 0; i < 2; i++ {
			s.Publish(id, &Event{Data: []byte(fmt.Sprintf("%s-h%d", id, i))})
		}
	}
	// Let the per-stream run loops assign log IDs and finish seeding.
	time.Sleep(200 * time.Millisecond)

	handlerDone := make(chan struct{})
	go func() {
		defer close(handlerDone)
		s.ServeMultiHTTP(rec, req)
	}()

	// Initial header flush accounts for one Flush; 6 replay frames expected
	// (hot-a 2, hot-b 1, sparse 2, doomed 1).
	waitUntil(t, 2*time.Second, func() bool { return rec.flushCount() >= 7 }, "replay frames")

	const hotN = 24
	for i := 0; i < hotN; i++ {
		s.Publish("hot-a", &Event{Data: []byte(fmt.Sprintf("hot-a-l%d", i))})
		s.Publish("hot-b", &Event{Data: []byte(fmt.Sprintf("hot-b-l%d", i))})
	}
	for i := 0; i < 3; i++ {
		s.Publish("sparse", &Event{Data: []byte(fmt.Sprintf("sparse-l%d", i))})
	}
	s.Publish("doomed", &Event{Data: []byte("doomed-l0")})

	// 6 replay + 24+24+3+1 live = 58 frames (+1 header flush).
	waitUntil(t, 5*time.Second, func() bool { return rec.flushCount() >= 59 }, "live frames")

	// Remove the doomed stream: only its subscription must end.
	s.RemoveStream("doomed")
	waitUntil(t, 2*time.Second, func() bool {
		return bytes.Contains(rec.snapshot(), []byte(MultiControlStreamRemoved))
	}, "stream-removed control")

	// The other streams keep flowing after the removal.
	for i := 0; i < 5; i++ {
		s.Publish("hot-a", &Event{Data: []byte(fmt.Sprintf("hot-a-x%d", i))})
		s.Publish("hot-b", &Event{Data: []byte(fmt.Sprintf("hot-b-x%d", i))})
	}
	s.Publish("sparse", &Event{Data: []byte("sparse-late")})
	// 11 more data frames + 1 removal control (+header already counted).
	waitUntil(t, 5*time.Second, func() bool { return rec.flushCount() >= 71 }, "continuation frames")

	cancel()
	select {
	case <-handlerDone:
	case <-time.After(2 * time.Second):
		t.Fatal("multi handler did not return after cancel")
	}
	// Give the Stream run loops a moment to process deregistration.
	time.Sleep(100 * time.Millisecond)

	frames := parseRecordedFrames(t, rec)
	byStream := dataEventsByStream(frames)
	controls := recordedControls(t, frames)

	require.Len(t, controls, 1, "exactly one control notification")
	assert.Equal(t, MultiControlStreamRemoved, controls[0].Type)
	assert.Equal(t, "doomed", controls[0].Stream)
	assert.Equal(t, MultiDropReasonStreamClosed, controls[0].Reason)

	// Exact per-stream original ID sequences (IDs are stream-local and
	// independent across streams that share numeric values).
	wantIDs := func(prefix string, from, to int) []string {
		var out []string
		for i := from; i <= to; i++ {
			out = append(out, strconv.Itoa(i))
		}
		return out
	}
	assert.Equal(t, wantIDs("hot-a", 0, 30), eventIDs(byStream["hot-a"]), "hot-a full sequence")
	assert.Equal(t, wantIDs("hot-b", 1, 30), eventIDs(byStream["hot-b"]), "hot-b cursor replay + live")
	assert.Equal(t, wantIDs("sparse", 0, 5), eventIDs(byStream["sparse"]), "sparse sequence")
	assert.Equal(t, []string{"1", "2"}, eventIDs(byStream["doomed"]), "doomed cursor replay + one live")

	// Every data frame carries its explicit source stream; the pair
	// (stream, original ID) is globally unique on the connection.
	pairs := make(map[string]bool)
	for _, ev := range frames {
		if bytes.Equal(ev.Event, []byte(MultiControlEvent)) {
			continue
		}
		assert.NotEmpty(t, ev.Stream)
		key := string(ev.Stream) + "\x00" + string(ev.ID)
		assert.False(t, pairs[key], "duplicate stream/id pair %s", key)
		pairs[key] = true
		assert.NotContains(t, string(ev.ID), "hot")
	}

	// Fairness at the integrated level: the wire order interleaves streams
	// across scan turns instead of emitting one stream's whole backlog before
	// the others. The strict round-robin starvation guarantee is proved
	// deterministically by TestMultiSchedulerRoundRobinFairness.
	wireOrder := streamWireOrder(frames)
	transitions := 0
	for i := 1; i < len(wireOrder); i++ {
		if wireOrder[i] != wireOrder[i-1] {
			transitions++
		}
	}
	assert.Greater(t, transitions, len(streamIDs)-1, "wire order must interleave streams")
	assert.Contains(t, wireOrder, "sparse")
	// Every stream's frames appear before cancellation released them.
	for _, id := range streamIDs {
		assert.NotEmpty(t, byStream[id], "stream %s delivered no frames", id)
	}

	// Cancellation released every per-stream subscription.
	for _, id := range []string{"hot-a", "hot-b", "sparse"} {
		st := s.getStream(id)
		require.NotNil(t, st)
		assert.Equal(t, 0, st.getMultiSinkCount(), "sinks for %s released", id)
	}
	assert.Nil(t, s.getStream("doomed")) // removed from the server registry
	assert.False(t, stackContains("(*multiSession).run"), "scheduler goroutine leaked")
	assert.False(t, stackContains("ServeMultiHTTP"), "multi handler goroutine leaked")
}

func eventIDs(events []*Event) []string {
	out := make([]string, 0, len(events))
	for _, ev := range events {
		out = append(out, string(ev.ID))
	}
	return out
}

func streamWireOrder(frames []*Event) []string {
	var order []string
	for _, ev := range frames {
		if bytes.Equal(ev.Event, []byte(MultiControlEvent)) {
			continue
		}
		order = append(order, string(ev.Stream))
	}
	return order
}

// TestMultiOverflowPolicy verifies the explicit per-stream pending limit: a
// flooded stream is detached with one stream-dropped control event while the
// other stream keeps delivering; after the policy fires the dropped stream
// never reaches the connection again and cancellation releases all sinks.
func TestMultiOverflowPolicy(t *testing.T) {
	s := New()
	s.MultiPendingSize = 3 // tiny per-stream cap to trigger the policy deterministically
	defer s.Close()

	bad := s.CreateStream("bad")
	good := s.CreateStream("good")

	rec := newFrameRecorder()
	rec.holdWrites() // simulate a slow writer so queues actually fill
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	q := url.Values{}
	q.Add("stream", "bad")
	q.Add("stream", "good")
	req := httptest.NewRequest("GET", "/events/multi?"+q.Encode(), nil).WithContext(ctx)

	handlerDone := make(chan struct{})
	go func() { defer close(handlerDone); s.ServeMultiHTTP(rec, req) }()

	waitUntil(t, time.Second, func() bool {
		return bad.getMultiSinkCount() == 1 && good.getMultiSinkCount() == 1
	}, "both sinks registered")
	// The header flush happens after the handler registered every sink; a
	// short settle lets the per-stream run loops finish their (empty)
	// registration/replay cases so the flood below exercises live overflow.
	waitUntil(t, time.Second, func() bool { return rec.flushCount() >= 1 }, "response headers flushed")
	time.Sleep(100 * time.Millisecond)

	// Flood only "bad" far beyond its cap; give "good" a single event so its
	// small queue cannot overflow while the writer gate is held.
	for i := 0; i < 20; i++ {
		s.Publish("bad", &Event{Data: []byte(fmt.Sprintf("bad-%d", i))})
	}
	s.Publish("good", &Event{Data: []byte("good-0")})

	waitUntil(t, time.Second, func() bool { return bad.getMultiSinkCount() == 0 }, "bad sink detached")

	rec.releaseWrites()
	waitUntil(t, 5*time.Second, func() bool {
		body := rec.snapshot()
		return bytes.Contains(body, []byte(MultiControlStreamDropped)) &&
			bytes.Contains(body, []byte(MultiDropReasonPendingLimit))
	}, "drop control frame")

	// The surviving stream's initial event must be delivered first.
	waitUntil(t, 5*time.Second, func() bool {
		return bytes.Contains(rec.snapshot(), []byte("good-0"))
	}, "good initial event delivered")

	// Keep publishing to both streams after the policy decision. The bad
	// stream is detached so its publishes have no sink; pace the good
	// continuation to delivery so its own small queue never spuriously fills.
	for i := 0; i < 10; i++ {
		s.Publish("bad", &Event{Data: []byte(fmt.Sprintf("bad-more-%d", i))})
	}
	for i := 0; i < 5; i++ {
		marker := fmt.Sprintf("good-next-%d", i)
		s.Publish("good", &Event{Data: []byte(marker)})
		waitUntil(t, 5*time.Second, func() bool {
			return bytes.Contains(rec.snapshot(), []byte(marker))
		}, "good continuation "+marker)
	}

	cancel()
	select {
	case <-handlerDone:
	case <-time.After(2 * time.Second):
		t.Fatal("multi handler did not return after cancel")
	}
	time.Sleep(100 * time.Millisecond)

	frames := parseRecordedFrames(t, rec)
	controls := recordedControls(t, frames)
	byStream := dataEventsByStream(frames)

	require.Len(t, controls, 1, "exactly one control notification")
	assert.Equal(t, MultiControlStreamDropped, controls[0].Type)
	assert.Equal(t, "bad", controls[0].Stream)
	assert.Equal(t, MultiDropReasonPendingLimit, controls[0].Reason)
	assert.Equal(t, 3, controls[0].Limit)
	// The control carries the last accepted original stream-local ID; it is
	// a plain numeric ID from that stream's log (never a composite string).
	assert.Regexp(t, `^[0-9]+$`, controls[0].ID)

	// The good stream delivered every event (1 initial + 5 continuation) in
	// order, unaffected by the bad stream's overflow.
	assert.Equal(t, []string{"0", "1", "2", "3", "4", "5"}, eventIDs(byStream["good"]))
	goodData := map[string]bool{}
	for _, ev := range byStream["good"] {
		goodData[string(ev.Data)] = true
	}
	for i := 0; i < 5; i++ {
		assert.True(t, goodData[fmt.Sprintf("good-next-%d", i)])
	}

	// At most the cap worth of bad events could have been accepted before
	// detachment, and no bad data frame may follow the drop control.
	assert.LessOrEqual(t, len(byStream["bad"]), 3)
	controlPos := -1
	for i, ev := range frames {
		if bytes.Equal(ev.Event, []byte(MultiControlEvent)) && string(ev.Stream) == "bad" {
			controlPos = i
		}
	}
	require.GreaterOrEqual(t, controlPos, 0)
	for i, ev := range frames {
		if i > controlPos && string(ev.Stream) == "bad" && !bytes.Equal(ev.Event, []byte(MultiControlEvent)) {
			t.Fatalf("bad stream frame after drop control at position %d", i)
		}
	}

	assert.Equal(t, 0, bad.getMultiSinkCount())
	assert.Equal(t, 0, good.getMultiSinkCount(), "good sink released on cancel")
}

// TestMultiClientFakeTransport exercises the real Go client multi callback,
// cursor updates, control decoding and cancellation release over an in-memory
// HTTP transport (no TCP bind).
func TestMultiClientFakeTransport(t *testing.T) {
	pipeReader, pipeWriter := io.Pipe()
	var capturedQuery url.Values
	var queryMu sync.Mutex

	rt := roundTripFunc(func(req *http.Request) (*http.Response, error) {
		queryMu.Lock()
		capturedQuery = req.URL.Query()
		queryMu.Unlock()
		go writeFakeMultiStream(t, pipeWriter, req.Context())
		return &http.Response{
			StatusCode: http.StatusOK,
			Header:     http.Header{"Content-Type": []string{"text/event-stream"}},
			Body:       pipeReader,
		}, nil
	})

	client := NewClient("http://multi.example/events/multi")
	client.Connection = &http.Client{Transport: rt}

	cursor := NewCursor()
	cursor.Set("a", "3") // resume hint; the wire below restarts from 0 for the test

	var mu sync.Mutex
	var received []*MultiEvent
	eventSignal := make(chan struct{}, 32)

	ctx, cancel := context.WithCancel(context.Background())
	errCh := make(chan error, 1)
	go func() {
		errCh <- client.SubscribeMultiWithContext(ctx, []string{"a", "b", "c"}, cursor, func(me *MultiEvent) {
			mu.Lock()
			received = append(received, me)
			mu.Unlock()
			select {
			case eventSignal <- struct{}{}:
			default:
			}
		})
	}()

	waitUntil(t, 3*time.Second, func() bool {
		mu.Lock()
		defer mu.Unlock()
		return len(received) == 5
	}, "five multi events")

	mu.Lock()
	got := make([]*MultiEvent, len(received))
	copy(got, received)
	mu.Unlock()

	require.Len(t, got, 5)
	assert.Equal(t, "a", got[0].Stream)
	assert.Equal(t, "0", string(got[0].Event.ID))
	assert.Equal(t, []byte("a0"), got[0].Event.Data)
	assert.Nil(t, got[0].Control)

	assert.Equal(t, "b", got[1].Stream)
	assert.Equal(t, "0", string(got[1].Event.ID))
	assert.Equal(t, "a", got[2].Stream)
	assert.Equal(t, "1", string(got[2].Event.ID))

	require.NotNil(t, got[3].Control)
	assert.Equal(t, "c", got[3].Stream)
	assert.Equal(t, MultiControlStreamDropped, got[3].Control.Type)
	assert.Equal(t, MultiDropReasonPendingLimit, got[3].Control.Reason)

	assert.Equal(t, "b", got[4].Stream)
	assert.Equal(t, "1", string(got[4].Event.ID))

	// Cursor tracks each stream's original IDs independently.
	idA, ok := cursor.Get("a")
	require.True(t, ok)
	assert.Equal(t, "1", idA)
	idB, ok := cursor.Get("b")
	require.True(t, ok)
	assert.Equal(t, "1", idB)

	// The request used repeated stream params and an explicit JSON cursor.
	queryMu.Lock()
	q := capturedQuery
	queryMu.Unlock()
	require.NotNil(t, q)
	assert.Equal(t, []string{"a", "b", "c"}, q["stream"])
	assert.Equal(t, "1", q.Get("multi"))
	cursorParam := q.Get("cursors")
	decoded, err := DecodeCursor(cursorParam)
	require.NoError(t, err)
	resumeA, _ := decoded.Get("a")
	assert.Equal(t, "3", resumeA)

	cancel()
	select {
	case err := <-errCh:
		assert.NoError(t, err)
	case <-time.After(3 * time.Second):
		t.Fatal("SubscribeMultiWithContext did not return after cancel")
	}

	waitUntil(t, time.Second, func() bool { return !stackContains("multiReadLoop") }, "client read loop released")
}

type roundTripFunc func(*http.Request) (*http.Response, error)

func (f roundTripFunc) RoundTrip(req *http.Request) (*http.Response, error) { return f(req) }

// writeFakeMultiStream writes a canonical multi-stream wire sequence through
// the server's own frame writer, then closes the pipe when the request context
// is canceled.
func writeFakeMultiStream(t *testing.T, w io.Writer, ctx context.Context) {
	t.Helper()
	s := New()
	frames := []struct {
		stream string
		ev     *Event
	}{
		{"a", &Event{ID: []byte("0"), Data: []byte("a0")}},
		{"b", &Event{ID: []byte("0"), Data: []byte("b0")}},
		{"a", &Event{ID: []byte("1"), Data: []byte("a1")}},
		{"c", &Event{Event: []byte(MultiControlEvent), Data: mustJSON(StreamControl{
			Type: MultiControlStreamDropped, Stream: "c", Reason: MultiDropReasonPendingLimit, Limit: 4,
		})}},
		{"b", &Event{ID: []byte("1"), Data: []byte("b1")}},
	}
	for _, f := range frames {
		if err := writeMultiFrame(w, s, f.stream, f.ev); err != nil {
			return
		}
	}
	<-ctx.Done()
	_ = w.(*io.PipeWriter).CloseWithError(io.EOF)
}

func mustJSON(v interface{}) []byte {
	b, err := json.Marshal(v)
	if err != nil {
		panic(err)
	}
	return b
}

// TestMultiHTTPIntegrationScenario is the full TCP end-to-end controlled
// scenario (two hot streams + one occasional + one removed) using the real
// httptest server and the Go multi client. It requires loopback bind support
// (as the upstream test suite does).
func TestMultiHTTPIntegrationScenario(t *testing.T) {
	s := New()
	s.MultiPendingSize = 64
	defer s.Close()

	mux := http.NewServeMux()
	mux.HandleFunc("/events/multi", s.ServeMultiHTTP)
	mux.HandleFunc("/events", s.ServeHTTP)
	server := httptest.NewServer(mux)
	defer server.Close()

	streamIDs := []string{"hot-a", "hot-b", "sparse", "doomed"}
	for _, id := range streamIDs {
		s.CreateStream(id)
		for i := 0; i < 2; i++ {
			s.Publish(id, &Event{Data: []byte(fmt.Sprintf("%s-h%d", id, i))})
		}
	}
	time.Sleep(200 * time.Millisecond)

	client := NewClient(server.URL + "/events/multi")
	client.ReconnectStrategy = backoff.WithMaxTries(backoff.NewExponentialBackOff(), 2)

	cursor := NewCursor()
	cursor.Set("hot-a", "0")
	cursor.Set("hot-b", "1")
	cursor.Set("doomed", "1")

	var mu sync.Mutex
	var all []*MultiEvent
	var dataCount int64
	var controlCount int64
	ctx, cancel := context.WithCancel(context.Background())
	errCh := make(chan error, 1)
	go func() {
		errCh <- client.SubscribeMultiWithContext(ctx, streamIDs, cursor, func(me *MultiEvent) {
			mu.Lock()
			all = append(all, me)
			mu.Unlock()
			if me.Control != nil {
				atomic.AddInt64(&controlCount, 1)
			} else {
				atomic.AddInt64(&dataCount, 1)
			}
		})
	}()

	waitUntil(t, 3*time.Second, func() bool { return atomic.LoadInt64(&dataCount) == 6 }, "replay delivered")

	for i := 0; i < 16; i++ {
		s.Publish("hot-a", &Event{Data: []byte(fmt.Sprintf("hot-a-l%d", i))})
		s.Publish("hot-b", &Event{Data: []byte(fmt.Sprintf("hot-b-l%d", i))})
	}
	for i := 0; i < 4; i++ {
		s.Publish("sparse", &Event{Data: []byte(fmt.Sprintf("sparse-l%d", i))})
	}
	s.Publish("doomed", &Event{Data: []byte("doomed-l0")})
	// 6 replay + 32 hot + 4 sparse + 1 doomed = 43 data events.
	waitUntil(t, 5*time.Second, func() bool { return atomic.LoadInt64(&dataCount) == 43 }, "live batch delivered")

	s.RemoveStream("doomed")
	waitUntil(t, 5*time.Second, func() bool { return atomic.LoadInt64(&controlCount) == 1 }, "removal control delivered")

	for i := 0; i < 4; i++ {
		s.Publish("hot-a", &Event{Data: []byte(fmt.Sprintf("hot-a-x%d", i))})
		s.Publish("hot-b", &Event{Data: []byte(fmt.Sprintf("hot-b-x%d", i))})
	}
	s.Publish("sparse", &Event{Data: []byte("sparse-late")})
	// 43 + 8 hot tail + 1 sparse = 52 data events.
	waitUntil(t, 5*time.Second, func() bool { return atomic.LoadInt64(&dataCount) == 52 }, "post-removal events")

	mu.Lock()
	var removedCtrl *StreamControl
	for _, me := range all {
		if me.Control != nil && me.Control.Stream == "doomed" {
			removedCtrl = me.Control
		}
	}
	mu.Unlock()
	require.NotNil(t, removedCtrl)
	assert.Equal(t, MultiControlStreamRemoved, removedCtrl.Type)

	// Fairness over the real connection: the delivered stream tags alternate
	// across round-robin turns instead of one hot stream's backlog arriving
	// as one contiguous block. The deterministic starvation proof is in
	// TestMultiSchedulerRoundRobinFairness.
	mu.Lock()
	var wireStreams []string
	for _, me := range all {
		if me.Control == nil {
			wireStreams = append(wireStreams, me.Stream)
		}
	}
	mu.Unlock()
	require.NotEmpty(t, wireStreams)
	transitions := 0
	for i := 1; i < len(wireStreams); i++ {
		if wireStreams[i] != wireStreams[i-1] {
			transitions++
		}
	}
	assert.Greater(t, transitions, 3, "multi-stream wire order must interleave streams")
	assert.Contains(t, wireStreams, "sparse")
	assert.Contains(t, wireStreams, "doomed")

	cancel()
	select {
	case err := <-errCh:
		t.Logf("SubscribeMulti returned after cancel: %v", err)
	case <-time.After(10 * time.Second):
		t.Fatal("SubscribeMulti did not return after cancel")
	}

	waitUntil(t, 3*time.Second, func() bool {
		for _, id := range streamIDs {
			st := s.getStream(id)
			if st != nil && st.getMultiSinkCount() != 0 {
				return false
			}
		}
		return true
	}, "all multi sinks released")

	time.Sleep(200 * time.Millisecond)
	assert.False(t, stackContains("multiReadLoop"), "client read loop leaked")
}

// TestClassicSingleStreamHandlerInProcess guards the original entry point and
// client wire format without requiring a TCP listener.
func TestClassicSingleStreamHandlerInProcess(t *testing.T) {
	s := New()
	defer s.Close()
	s.CreateStream("classic")

	rec := newFrameRecorder()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	req := httptest.NewRequest("GET", "/events?stream=classic", nil).WithContext(ctx)

	done := make(chan struct{})
	go func() { defer close(done); s.ServeHTTP(rec, req) }()

	waitUntil(t, time.Second, func() bool { return rec.flushCount() >= 1 }, "headers flushed")
	s.Publish("classic", &Event{Data: []byte("classic-ok")})
	waitUntil(t, 2*time.Second, func() bool { return bytes.Contains(rec.snapshot(), []byte("classic-ok")) }, "classic event")

	cancel()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("classic handler did not return after cancel")
	}

	frames := parseRecordedFrames(t, rec)
	var found bool
	for _, ev := range frames {
		if bytes.Equal(ev.Data, []byte("classic-ok")) {
			found = true
			assert.Empty(t, ev.Stream, "single-stream endpoint must not emit a stream field")
		}
	}
	assert.True(t, found)
	assert.False(t, stackContains("ServeHTTP"), "classic handler goroutine leaked")
}

// TestServeHTTPMultiBranch proves the classic ServeHTTP mount upgrades to the
// multi protocol when the comma-separated "streams" parameter is used, while
// keeping the same handler entry point users already mount.
func TestServeHTTPMultiBranch(t *testing.T) {
	s := New()
	defer s.Close()
	s.CreateStream("alpha")
	s.CreateStream("beta")

	rec := newFrameRecorder()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	req := httptest.NewRequest("GET", "/events?streams=alpha,beta", nil).WithContext(ctx)

	done := make(chan struct{})
	go func() { defer close(done); s.ServeHTTP(rec, req) }()

	waitUntil(t, time.Second, func() bool { return rec.flushCount() >= 1 }, "headers flushed")
	s.Publish("alpha", &Event{Data: []byte("alpha-1")})
	s.Publish("beta", &Event{Data: []byte("beta-1")})
	waitUntil(t, 2*time.Second, func() bool {
		body := rec.snapshot()
		return bytes.Contains(body, []byte("alpha-1")) && bytes.Contains(body, []byte("beta-1"))
	}, "both streams delivered via ServeHTTP multi branch")

	cancel()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("ServeHTTP multi branch did not return after cancel")
	}

	frames := parseRecordedFrames(t, rec)
	byStream := dataEventsByStream(frames)
	assert.Contains(t, byStream, "alpha")
	assert.Contains(t, byStream, "beta")
	assert.Equal(t, []string{"0"}, eventIDs(byStream["alpha"]))
	assert.Equal(t, []string{"0"}, eventIDs(byStream["beta"]))
	assert.False(t, stackContains("serveMulti"), "multi handler goroutine leaked")
}

// TestMultiNoPerEventGoroutines floods two hot streams and checks that the
// connection leaves no scheduler/read-loop goroutine behind and that the
// goroutine count does not grow with the number of events.
func TestMultiNoPerEventGoroutines(t *testing.T) {
	s := New()
	s.MultiPendingSize = 4096
	defer s.Close()

	rec := newFrameRecorder()
	ctx, cancel := context.WithCancel(context.Background())
	req := httptest.NewRequest("GET", "/events/multi?stream=h1&stream=h2", nil).WithContext(ctx)

	h1 := s.CreateStream("h1")
	h2 := s.CreateStream("h2")
	done := make(chan struct{})
	go func() { defer close(done); s.ServeMultiHTTP(rec, req) }()

	waitUntil(t, time.Second, func() bool {
		return h1.getMultiSinkCount() == 1 && h2.getMultiSinkCount() == 1
	}, "sinks registered")

	baseGoroutines := runtime.NumGoroutine()
	const n = 2000
	for i := 0; i < n; i++ {
		s.Publish("h1", &Event{Data: []byte("x")})
		s.Publish("h2", &Event{Data: []byte("y")})
	}
	waitUntil(t, 10*time.Second, func() bool { return rec.flushCount() >= int64(2*n)+1 }, "all events flushed")

	cancel()
	select {
	case <-done:
	case <-time.After(3 * time.Second):
		t.Fatal("handler did not return")
	}
	time.Sleep(300 * time.Millisecond)

	assert.Equal(t, 0, h1.getMultiSinkCount())
	assert.Equal(t, 0, h2.getMultiSinkCount())
	assert.False(t, stackContains("(*multiSession).run"))
	assert.False(t, stackContains("multiReadLoop"))

	afterGoroutines := runtime.NumGoroutine()
	assert.LessOrEqual(t, afterGoroutines, baseGoroutines+4,
		"goroutine count grew from %d to %d after %d events", baseGoroutines, afterGoroutines, 2*n)
}
