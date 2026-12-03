/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

package sse

import (
	"net/url"
	"sync"
	"sync/atomic"
)

// Stream ...
type Stream struct {
	ID              string
	event           chan *Event
	quit            chan struct{}
	quitOnce        sync.Once
	register        chan *Subscriber
	deregister      chan *Subscriber
	subscribers     []*Subscriber
	Eventlog        EventLog
	subscriberCount int32
	// Enables replaying of eventlog to newly added subscribers
	AutoReplay   bool
	isAutoStream bool

	// Specifies the function to run when client subscribe or un-subscribe
	OnSubscribe   func(streamID string, sub *Subscriber)
	OnUnsubscribe func(streamID string, sub *Subscriber)

	// Multi-stream connection sinks attached to this stream. Each sink is
	// the per-stream queue of one multi HTTP connection and is serviced by
	// that connection's fair scheduler.
	multiRegister   chan *multiSink
	multiDeregister chan *multiSink
	multiSinks      []*multiSink
	multiCount      int32
}

// newStream returns a new stream
func newStream(id string, buffSize int, replay, isAutoStream bool, onSubscribe, onUnsubscribe func(string, *Subscriber)) *Stream {
	return &Stream{
		ID:              id,
		AutoReplay:      replay,
		subscribers:     make([]*Subscriber, 0),
		isAutoStream:    isAutoStream,
		register:        make(chan *Subscriber),
		deregister:      make(chan *Subscriber),
		multiRegister:   make(chan *multiSink),
		multiDeregister: make(chan *multiSink),
		multiSinks:      make([]*multiSink, 0),
		event:           make(chan *Event, buffSize),
		quit:            make(chan struct{}),
		Eventlog:        make(EventLog, 0),
		OnSubscribe:     onSubscribe,
		OnUnsubscribe:   onUnsubscribe,
	}
}

func (str *Stream) run() {
	go func(str *Stream) {
		for {
			select {
			// Add new subscriber
			case subscriber := <-str.register:
				str.subscribers = append(str.subscribers, subscriber)
				if str.AutoReplay {
					str.Eventlog.Replay(subscriber)
				}

			// Remove closed subscriber
			case subscriber := <-str.deregister:
				i := str.getSubIndex(subscriber)
				if i != -1 {
					str.removeSubscriber(i)
				}

				if str.OnUnsubscribe != nil {
					go str.OnUnsubscribe(str.ID, subscriber)
				}

			// Add a multi-stream connection sink
			case sink := <-str.multiRegister:
				str.multiSinks = append(str.multiSinks, sink)
				if str.AutoReplay {
					// Replay and live delivery enter the same per-stream
					// queue; the connection's fair scheduler drains both.
					str.Eventlog.ReplayTo(sink.queue, sink.startID)
					// Replay does not go through the live fan-out path that
					// signals wake, so nudge the scheduler here. The wake
					// channel is buffered/coalescing, which also covers the
					// race where the scheduler's first scan ran before the
					// replay enqueues.
					select {
					case sink.wake <- struct{}{}:
					default:
					}
				}

			// Remove a multi-stream connection sink
			case sink := <-str.multiDeregister:
				str.removeMultiSink(sink)

			// Publish event to subscribers
			case event := <-str.event:
				if str.AutoReplay {
					str.Eventlog.Add(event)
				}
				for i := range str.subscribers {
					str.subscribers[i].connection <- event
				}
				// Multi sinks use a non-blocking enqueue with an explicit
				// per-sink pending limit. A full queue detaches only that
				// sink (one stream of one multi connection) and notifies the
				// session; the stream loop and every other sink keep moving.
				for i := 0; i < len(str.multiSinks); {
					sink := str.multiSinks[i]
					select {
					case sink.queue <- event:
						sink.lastID = string(event.ID)
						select {
						case sink.wake <- struct{}{}:
						default:
						}
						i++
					default:
						str.dropMultiSinkAt(i, sink, MultiDropReasonPendingLimit)
					}
				}

			// Shutdown if the server closes
			case <-str.quit:
				// remove connections
				str.removeAllSubscribers()
				str.removeAllMultiSinks(MultiDropReasonStreamClosed)
				return
			}
		}
	}(str)
}

func (str *Stream) close() {
	str.quitOnce.Do(func() {
		close(str.quit)
	})
}

func (str *Stream) getSubIndex(sub *Subscriber) int {
	for i := range str.subscribers {
		if str.subscribers[i] == sub {
			return i
		}
	}
	return -1
}

// addSubscriber will create a new subscriber on a stream
func (str *Stream) addSubscriber(eventid int, url *url.URL) *Subscriber {
	atomic.AddInt32(&str.subscriberCount, 1)
	sub := &Subscriber{
		eventid:    eventid,
		quit:       str.deregister,
		connection: make(chan *Event, 64),
		URL:        url,
	}

	if str.isAutoStream {
		sub.removed = make(chan struct{}, 1)
	}

	str.register <- sub

	if str.OnSubscribe != nil {
		go str.OnSubscribe(str.ID, sub)
	}

	return sub
}

func (str *Stream) removeSubscriber(i int) {
	atomic.AddInt32(&str.subscriberCount, -1)
	close(str.subscribers[i].connection)
	if str.subscribers[i].removed != nil {
		str.subscribers[i].removed <- struct{}{}
		close(str.subscribers[i].removed)
	}
	str.subscribers = append(str.subscribers[:i], str.subscribers[i+1:]...)
}

func (str *Stream) removeAllSubscribers() {
	for i := 0; i < len(str.subscribers); i++ {
		close(str.subscribers[i].connection)
		if str.subscribers[i].removed != nil {
			str.subscribers[i].removed <- struct{}{}
			close(str.subscribers[i].removed)
		}
	}
	atomic.StoreInt32(&str.subscriberCount, 0)
	str.subscribers = str.subscribers[:0]
}

func (str *Stream) getSubscriberCount() int {
	return int(atomic.LoadInt32(&str.subscriberCount))
}

// registerMultiSink attaches a multi-stream connection's per-stream sink.
// It returns once the stream run loop has accepted the sink; any replay is
// performed by the run loop into the sink's bounded queue.
func (str *Stream) registerMultiSink(sink *multiSink) {
	atomic.AddInt32(&str.multiCount, 1)
	str.multiRegister <- sink
}

// deregisterMultiSink detaches a sink and waits until the stream run loop has
// removed it. It is safe to call for a sink that was already detached by an
// overflow or by stream shutdown.
func (str *Stream) deregisterMultiSink(sink *multiSink) {
	select {
	case str.multiDeregister <- sink:
	case <-str.quit:
	}
	<-sink.removed
}

func (str *Stream) removeMultiSink(sink *multiSink) {
	for i, candidate := range str.multiSinks {
		if candidate == sink {
			str.multiSinks = append(str.multiSinks[:i], str.multiSinks[i+1:]...)
			atomic.AddInt32(&str.multiCount, -1)
			close(sink.removed)
			return
		}
	}
}

// dropMultiSinkAt detaches the sink at index i after its pending queue
// overflowed and notifies the owning multi session with a control notice.
// It runs on the stream run goroutine.
func (str *Stream) dropMultiSinkAt(i int, sink *multiSink, reason string) {
	str.multiSinks = append(str.multiSinks[:i], str.multiSinks[i+1:]...)
	atomic.AddInt32(&str.multiCount, -1)
	close(sink.removed)

	notice := &multiControl{
		sink: sink,
		ctrl: &StreamControl{
			Type:   MultiControlStreamDropped,
			Stream: str.ID,
			Reason: reason,
			Limit:  cap(sink.queue),
			ID:     sink.lastID,
		},
	}
	select {
	case sink.controls <- notice:
	default:
		// The session control buffer is full or gone; the sink is already
		// detached so the stream loop never touches it again.
	}
}

// removeAllMultiSinks detaches every multi sink when the stream shuts down
// and tells each owning session that its stream subscription ended.
func (str *Stream) removeAllMultiSinks(reason string) {
	for _, sink := range str.multiSinks {
		atomic.AddInt32(&str.multiCount, -1)
		close(sink.removed)
		notice := &multiControl{
			sink: sink,
			ctrl: &StreamControl{
				Type:   MultiControlStreamRemoved,
				Stream: str.ID,
				Reason: reason,
				ID:     sink.lastID,
			},
		}
		select {
		case sink.controls <- notice:
		default:
		}
	}
	str.multiSinks = str.multiSinks[:0]
}

func (str *Stream) getMultiSinkCount() int {
	return int(atomic.LoadInt32(&str.multiCount))
}
