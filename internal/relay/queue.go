package relay

import (
	"encoding/json"
	"fmt"
	"math/rand"
	"sort"
	"sync"
	"time"

	"menusim/internal/protocol"
)

// Packet states.
const (
	StatePending   = "pending"   // held in the queue, not yet released
	StateDelivered = "delivered" // released to the menu SSE subscriber
	StateDropped   = "dropped"   // intentionally lost (simulated packet loss)
)

// Release orders for bulk release.
const (
	OrderArrival = "arrival"
	OrderReverse = "reverse"
	OrderShuffle = "shuffle"
)

// Packet is one structure packet living in the chaos queue.
type Packet struct {
	QID          string     `json:"qid"`
	Seq          int        `json:"seq"`
	Type         string     `json:"type"`
	DocID        string     `json:"docId"`
	Version      int        `json:"version"`
	BaseVersion  int        `json:"baseVersion"`
	Summary      string     `json:"summary"`
	State        string     `json:"state"`
	ArrivedAt    time.Time  `json:"arrivedAt"`
	DecidedAt    *time.Time `json:"decidedAt,omitempty"`
	ReleaseOrder int        `json:"releaseOrder,omitempty"`
	Note         string     `json:"note,omitempty"`

	raw json.RawMessage `json:"-"`
}

// Raw returns the original wire frame bytes for delivery.
func (p *Packet) Raw() []byte { return p.raw }

// QueueSnapshot is the JSON-safe queue state shown by the control page.
type QueueSnapshot struct {
	AutoStruct bool      `json:"autoStruct"`
	Packets    []*Packet `json:"packets"`
	Pending    int       `json:"pending"`
	Delivered  int       `json:"delivered"`
	Dropped    int       `json:"dropped"`
	Seq        int       `json:"seq"`
}

// Queue is the manually-controllable release queue for structure packets.
//
// In auto mode (default) every structure packet is delivered immediately on
// arrival and still recorded. In hold mode packets accumulate as pending and
// the operator (or a scenario script) may release them one by one in arbitrary
// order, release them all in arrival/reverse/shuffled order, or drop them to
// simulate packet loss.
type Queue struct {
	mu sync.Mutex

	packets    []*Packet
	seq        int
	releaseSeq int
	autoStruct bool
	rng        *rand.Rand

	// Deliver forwards raw frames to the menu role. It is injected by the
	// server so the queue stays transport-agnostic and testable.
	Deliver func(raw []byte)
	// OnChange is invoked after every mutation (outside the lock).
	OnChange func()
}

func NewQueue() *Queue {
	return &Queue{
		autoStruct: true,
		rng:        rand.New(rand.NewSource(time.Now().UnixNano())),
	}
}

// Snapshot returns a point-in-time copy safe to marshal.
func (q *Queue) Snapshot() QueueSnapshot {
	q.mu.Lock()
	defer q.mu.Unlock()
	pkts := make([]*Packet, len(q.packets))
	copy(pkts, q.packets)
	snap := QueueSnapshot{AutoStruct: q.autoStruct, Packets: pkts, Seq: q.seq}
	for _, p := range pkts {
		switch p.State {
		case StatePending:
			snap.Pending++
		case StateDelivered:
			snap.Delivered++
		case StateDropped:
			snap.Dropped++
		}
	}
	return snap
}

// Auto reports the current auto-release switch.
func (q *Queue) Auto() bool {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.autoStruct
}

// Enqueue records a structure packet. If auto-release is on it is delivered
// immediately; otherwise it waits as pending. The returned packet is always
// non-nil; immediate delivery happens after the lock is released.
func (q *Queue) Enqueue(raw []byte, meta protocol.Meta) *Packet {
	q.mu.Lock()
	q.seq++
	p := &Packet{
		QID:         fmt.Sprintf("q%03d", q.seq),
		Seq:         q.seq,
		Type:        meta.Type,
		DocID:       meta.DocID,
		Version:     meta.Version,
		BaseVersion: meta.BaseVersion,
		Summary:     summarize(meta),
		State:       StatePending,
		ArrivedAt:   time.Now(),
		raw:         append(json.RawMessage(nil), raw...),
	}
	q.packets = append(q.packets, p)

	var immediate bool
	if q.autoStruct {
		q.markDeliveredLocked(p)
		immediate = true
	}
	deliver := q.Deliver
	q.mu.Unlock()

	if immediate && deliver != nil {
		deliver(p.raw)
	}
	q.changed()
	return p
}

func (q *Queue) markDeliveredLocked(p *Packet) {
	now := time.Now()
	p.State = StateDelivered
	p.DecidedAt = &now
	q.releaseSeq++
	p.ReleaseOrder = q.releaseSeq
}

// Release releases one pending packet by QID.
func (q *Queue) Release(qid string) (*Packet, bool) {
	q.mu.Lock()
	var p *Packet
	for _, cand := range q.packets {
		if cand.QID == qid {
			p = cand
			break
		}
	}
	if p == nil || p.State != StatePending {
		q.mu.Unlock()
		return nil, false
	}
	q.markDeliveredLocked(p)
	raw := p.raw
	deliver := q.Deliver
	q.mu.Unlock()

	if deliver != nil {
		deliver(raw)
	}
	q.changed()
	return p, true
}

// Drop marks one pending packet as intentionally lost.
func (q *Queue) Drop(qid string) (*Packet, bool) {
	q.mu.Lock()
	var p *Packet
	for _, cand := range q.packets {
		if cand.QID == qid {
			p = cand
			break
		}
	}
	if p == nil || p.State != StatePending {
		q.mu.Unlock()
		return nil, false
	}
	now := time.Now()
	p.State = StateDropped
	p.DecidedAt = &now
	p.Note = "人为丢包"
	q.mu.Unlock()
	q.changed()
	return p, true
}

// ReleaseAll releases every pending packet in the requested order. The actual
// deliveries happen sequentially in the chosen order.
func (q *Queue) ReleaseAll(order string) []*Packet {
	q.mu.Lock()
	var pending []*Packet
	for _, p := range q.packets {
		if p.State == StatePending {
			pending = append(pending, p)
		}
	}
	switch order {
	case OrderReverse:
		for i, j := 0, len(pending)-1; i < j; i, j = i+1, j-1 {
			pending[i], pending[j] = pending[j], pending[i]
		}
	case OrderShuffle:
		q.rng.Shuffle(len(pending), func(i, j int) { pending[i], pending[j] = pending[j], pending[i] })
	case OrderArrival:
		fallthrough
	default:
		sort.SliceStable(pending, func(i, j int) bool { return pending[i].Seq < pending[j].Seq })
	}
	type delivery struct {
		p   *Packet
		raw []byte
	}
	ds := make([]delivery, 0, len(pending))
	for _, p := range pending {
		q.markDeliveredLocked(p)
		ds = append(ds, delivery{p: p, raw: p.raw})
	}
	deliver := q.Deliver
	q.mu.Unlock()

	for _, d := range ds {
		if deliver != nil {
			deliver(d.raw)
		}
	}
	q.changed()
	return pending
}

// SetAuto toggles immediate release. Turning auto back on flushes all pending
// packets in arrival order so the stream cannot stay stuck.
func (q *Queue) SetAuto(on bool) QueueSnapshot {
	q.mu.Lock()
	q.autoStruct = on
	q.mu.Unlock()
	if on {
		q.ReleaseAll(OrderArrival)
	}
	q.changed()
	return q.Snapshot()
}

// Reset clears the queue (used by the session reset control).
func (q *Queue) Reset() {
	q.mu.Lock()
	q.packets = nil
	q.seq = 0
	q.releaseSeq = 0
	q.mu.Unlock()
	q.changed()
}

// Packets returns a copy of all packet pointers (for tests/inspection).
func (q *Queue) Packets() []*Packet {
	q.mu.Lock()
	defer q.mu.Unlock()
	out := make([]*Packet, len(q.packets))
	copy(out, q.packets)
	return out
}

func (q *Queue) changed() {
	q.mu.Lock()
	cb := q.OnChange
	q.mu.Unlock()
	if cb != nil {
		cb()
	}
}

func summarize(m protocol.Meta) string {
	switch m.Type {
	case protocol.TypeDelta:
		return fmt.Sprintf("v%d ← base v%d · %d ops", m.Version, m.BaseVersion, len(m.Ops))
	case protocol.TypeSnapshot:
		return fmt.Sprintf("完整快照 v%d · %d items", m.Version, len(m.Items))
	default:
		return m.Type
	}
}
