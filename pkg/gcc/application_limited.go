// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package gcc

import (
	"container/list"
	"errors"
	"io"
	"sync"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/internal/cc"
	"github.com/pion/rtp"
)

// sampleHistorySize bounds the per-packet sample bookkeeping. It matches the
// feedback adapter history window: once a packet can no longer be reported by
// feedback its attribution entry is allowed to leave.
const sampleHistorySize = 250

// errNilNowFunction is returned by SendSideBWENow when it is configured with a
// nil clock.
var errNilNowFunction = errors.New("SendSideBWENow requires a non-nil clock function")

// SendSideBWENow sets the clock used by the bandwidth estimator. The same
// source drives the send and feedback entry points, the loss controller and
// the rate controller so tests can advance time deterministically.
func SendSideBWENow(now func() time.Time) Option {
	return func(e *SendSideBWE) error {
		if now == nil {
			return errNilNowFunction
		}
		e.nowFn = now

		return nil
	}
}

// SetApplicationLimited marks the estimator as application-limited. While
// limited, the application is not producing enough media to probe for more
// bandwidth, so samples generated in the limited phase may only hold or lower
// the target bitrate, never raise it.
//
// A phase is only started when the value actually changes: setting the same
// value again is a no-op and keeps the current phase. RTP contents, padding
// behavior and the pacer interface are unaffected. Calling this after Close
// returns ErrSendSideBWEClosed.
func (e *SendSideBWE) SetApplicationLimited(limited bool) error {
	e.closeLock.RLock()
	defer e.closeLock.RUnlock()
	if e.isClosed() {
		return ErrSendSideBWEClosed
	}

	e.phaseLock.Lock()
	defer e.phaseLock.Unlock()
	if e.limited == limited {
		return nil
	}
	e.limited = limited
	e.phaseID++

	return nil
}

// ApplicationLimited reports whether the estimator is currently in an
// application-limited phase.
func (e *SendSideBWE) ApplicationLimited() bool {
	e.phaseLock.Lock()
	defer e.phaseLock.Unlock()

	return e.limited
}

// phaseSnapshot captures the phase identifier and the limited flag. The
// snapshot is taken before a packet reaches the underlying writer so feedback
// can never be relabeled by a switch that happens while the write or a
// callback is in progress.
func (e *SendSideBWE) phaseSnapshot() (phaseID uint64, limited bool) {
	e.phaseLock.Lock()
	defer e.phaseLock.Unlock()

	return e.phaseID, e.limited
}

// applicationLimitedWriter wraps the stream's underlying writer. It records
// the send in the feedback history only after the writer reports a complete,
// error-free write of the full wire length; failed or short writes are rolled
// back and can never produce feedbackable samples.
func (e *SendSideBWE) applicationLimitedWriter(
	hdrExtID uint8, writer interceptor.RTPWriter,
) interceptor.RTPWriter {
	return interceptor.RTPWriterFunc(func(
		header *rtp.Header, payload []byte, attributes interceptor.Attributes,
	) (int, error) {
		// Attribute the packet before entering the writer: a toggle performed
		// from inside the writer or a bitrate callback must not move the packet
		// to another phase.
		phaseID, limited := e.phaseSnapshot()
		if hdrExtID != 0 {
			if attributes == nil {
				attributes = make(interceptor.Attributes)
			}
			attributes.Set(cc.TwccExtensionAttributesKey, hdrExtID)
		}
		if err := e.feedbackAdapter.OnSent(
			e.nowFn(), header, len(payload), attributes, phaseID, limited,
		); err != nil {
			return 0, err
		}

		n, err := writer.Write(header, payload, attributes)
		wireLength := header.MarshalSize() + len(payload)
		if err != nil || n != wireLength {
			// A failure or a short write must not be a feedbackable sample.
			e.feedbackAdapter.RollbackSent(header, attributes)
			if err != nil {
				return n, err
			}

			return n, io.ErrShortWrite
		}

		return n, nil
	})
}

// limitedTargetClamp implements the application-limited rule for a control
// update: candidates produced by limited-phase samples may only hold or lower
// the current target. The merge of the delay and loss candidates and all
// pacer/callback rules are unchanged.
func limitedTargetClamp(delayStats DelayStats, currentTarget, candidate int) int {
	if !delayStats.ApplicationLimited {
		return candidate
	}

	return min(candidate, currentTarget)
}

// beginControlWork tracks in-flight feedback processing so Close waits for it
// before releasing the controller state. Callers must hold closeLock for
// reading (WriteRTCP) or run inside the delay controller pipeline, whose
// shutdown is drained by delayController.Close before Close waits on the group.
func (e *SendSideBWE) beginControlWork() {
	e.controlWG.Add(1)
}

func (e *SendSideBWE) endControlWork() {
	e.controlWG.Done()
}

// feedbackSampleKey identifies a sent packet the same way the feedback
// history does: TWCC reports use SSRC 0 with the transport sequence, RFC 8888
// uses the media SSRC and RTP sequence number.
type feedbackSampleKey struct {
	ssrc           uint32
	sequenceNumber uint16
}

// feedbackSampleState records which controller already consumed the packet.
type feedbackSampleState uint8

const (
	sampleConsumedByLoss feedbackSampleState = 1 << iota
	sampleConsumedByDelay
)

type feedbackSampleEntry struct {
	key   feedbackSampleKey
	state feedbackSampleState
}

// feedbackSampleTracker guarantees each successfully sent packet produces at
// most one loss sample and at most one delay sample. A first loss observation
// may enter the loss controller; if the packet is later reported received, the
// repair may enter the delay controller once, but it can never enter the loss
// controller again. Repeated, overlapping or reordered feedback is deduplicated
// by send-time key, never relabeled by the current application-limited switch.
// The table is bounded to the feedback window size so it cannot grow without
// bound after packets leave the window.
type feedbackSampleTracker struct {
	lock      sync.Mutex
	capacity  int
	evictList *list.List
	items     map[feedbackSampleKey]*list.Element
}

func newFeedbackSampleTracker(capacity int) *feedbackSampleTracker {
	return &feedbackSampleTracker{
		capacity:  capacity,
		evictList: list.New(),
		items:     make(map[feedbackSampleKey]*list.Element),
	}
}

func (t *feedbackSampleTracker) stateFor(key feedbackSampleKey) (*feedbackSampleEntry, feedbackSampleState) {
	if ent, ok := t.items[key]; ok {
		t.evictList.MoveToFront(ent)
		if entry, ok := ent.Value.(*feedbackSampleEntry); ok {
			return entry, entry.state
		}
	}

	entry := &feedbackSampleEntry{key: key}
	ent := t.evictList.PushFront(entry)
	t.items[key] = ent
	if t.evictList.Len() > t.capacity {
		if oldest := t.evictList.Back(); oldest != nil {
			t.evictList.Remove(oldest)
			if evicted, ok := oldest.Value.(*feedbackSampleEntry); ok {
				delete(t.items, evicted.key)
			}
		}
	}

	return entry, entry.state
}

// takeLossAcks returns the feedback each packet contributes to the loss
// controller the first time it is reported, and marks it consumed. A packet
// therefore enters the loss controller at most once: a packet first reported
// lost and later repaired is rejected on the second report and can never feed
// the loss controller again. The first report, received or lost, is kept so the
// loss ratio keeps a correct denominator.
func (t *feedbackSampleTracker) takeLossAcks(acks []cc.Acknowledgment) []cc.Acknowledgment {
	t.lock.Lock()
	defer t.lock.Unlock()

	fresh := make([]cc.Acknowledgment, 0, len(acks))
	for _, ack := range acks {
		key := feedbackSampleKey{ssrc: ack.SSRC, sequenceNumber: ack.SequenceNumber}
		entry, state := t.stateFor(key)
		if state&sampleConsumedByLoss != 0 {
			continue
		}
		entry.state |= sampleConsumedByLoss
		fresh = append(fresh, ack)
	}

	return fresh
}

// takeDelayAcks returns only received packets (non-zero arrival) that the delay
// controller has not consumed yet, and marks them consumed. A loss observation
// does not spend the delay right, so a packet first reported lost and later
// repaired is allowed into the delay controller exactly once; duplicate arrival
// reports are rejected.
func (t *feedbackSampleTracker) takeDelayAcks(acks []cc.Acknowledgment) []cc.Acknowledgment {
	t.lock.Lock()
	defer t.lock.Unlock()

	fresh := make([]cc.Acknowledgment, 0, len(acks))
	for _, ack := range acks {
		if ack.Arrival.IsZero() {
			continue
		}
		key := feedbackSampleKey{ssrc: ack.SSRC, sequenceNumber: ack.SequenceNumber}
		entry, state := t.stateFor(key)
		if state&sampleConsumedByDelay != 0 {
			continue
		}
		entry.state |= sampleConsumedByDelay
		fresh = append(fresh, ack)
	}

	return fresh
}
