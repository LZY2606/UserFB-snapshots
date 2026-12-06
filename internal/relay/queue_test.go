package relay

import (
	"encoding/json"
	"testing"

	"menusim/internal/protocol"
)

func meta(t *testing.T, typ string, doc string, version, base int) protocol.Meta {
	t.Helper()
	raw, _ := json.Marshal(map[string]any{
		"type": typ, "from": protocol.RoleDocument, "to": protocol.RoleMenu,
		"docId": doc, "version": version, "baseVersion": base,
		"ops": []map[string]any{{"op": "upsert"}},
	})
	var m protocol.Meta
	if err := json.Unmarshal(raw, &m); err != nil {
		t.Fatal(err)
	}
	return m
}

func TestQueueAutoDeliver(t *testing.T) {
	q := NewQueue()
	var delivered [][]byte
	q.Deliver = func(raw []byte) { delivered = append(delivered, append([]byte(nil), raw...)) }

	p := q.Enqueue([]byte(`{"type":"delta","version":2}`), meta(t, "delta", "d1", 2, 1))
	if p.State != StateDelivered {
		t.Fatalf("auto mode: packet state = %s, want delivered", p.State)
	}
	if len(delivered) != 1 {
		t.Fatalf("expected 1 immediate delivery, got %d", len(delivered))
	}
	snap := q.Snapshot()
	if snap.Delivered != 1 || snap.Pending != 0 {
		t.Fatalf("snapshot counts = delivered %d pending %d", snap.Delivered, snap.Pending)
	}
}

func TestQueueHoldReleaseDropAndOrder(t *testing.T) {
	q := NewQueue()
	q.SetAuto(false)
	var order []string
	q.Deliver = func(raw []byte) {
		var m protocol.Meta
		_ = json.Unmarshal(raw, &m)
		order = append(order, m.Type+":"+itoa(m.Version))
	}

	p2 := q.Enqueue([]byte(`{"type":"delta","version":2}`), meta(t, "delta", "d1", 2, 1))
	p3 := q.Enqueue([]byte(`{"type":"delta","version":3}`), meta(t, "delta", "d1", 3, 2))
	p4 := q.Enqueue([]byte(`{"type":"snapshot","version":4}`), meta(t, "snapshot", "d1", 4, 0))

	if got := q.Snapshot().Pending; got != 3 {
		t.Fatalf("pending = %d, want 3", got)
	}

	// Drop the middle packet (simulated loss).
	if _, ok := q.Drop(p2.QID); !ok {
		t.Fatal("drop pending failed")
	}
	if _, ok := q.Drop(p2.QID); ok {
		t.Fatal("double drop should fail")
	}
	if p2.State != StateDropped {
		t.Fatalf("p2 state = %s, want dropped", p2.State)
	}

	// Release p3 out of order (before p4).
	if _, ok := q.Release(p3.QID); !ok {
		t.Fatal("release p3 failed")
	}
	if len(order) != 1 || order[0] != "delta:3" {
		t.Fatalf("delivery order = %v, want [delta:3]", order)
	}

	// ReleaseAll reverse releases only the remaining pending (p4).
	rel := q.ReleaseAll(OrderReverse)
	if len(rel) != 1 || rel[0].QID != p4.QID {
		t.Fatalf("release-all reverse = %+v", rel)
	}
	if order[1] != "snapshot:4" {
		t.Fatalf("delivery order = %v, want second snapshot:4", order)
	}

	snap := q.Snapshot()
	if snap.Pending != 0 || snap.Delivered != 2 || snap.Dropped != 1 {
		t.Fatalf("final counts pending=%d delivered=%d dropped=%d", snap.Pending, snap.Delivered, snap.Dropped)
	}
}

func TestQueueReleaseAllShuffleAndAutoFlush(t *testing.T) {
	q := NewQueue()
	q.SetAuto(false)
	q.Deliver = func([]byte) {}
	for i := 2; i <= 6; i++ {
		q.Enqueue([]byte(`{}`), meta(t, "delta", "d1", i, i-1))
	}
	if got := len(q.ReleaseAll(OrderShuffle)); got != 5 {
		t.Fatalf("shuffle release count = %d, want 5", got)
	}
	if q.Snapshot().Pending != 0 {
		t.Fatal("all packets should be delivered after release-all")
	}

	// Turning auto back on flushes pending in arrival order.
	q2 := NewQueue()
	q2.SetAuto(false)
	var seq []int
	q2.Deliver = func(raw []byte) {
		var m protocol.Meta
		_ = json.Unmarshal(raw, &m)
		seq = append(seq, m.Version)
	}
	raw2, _ := json.Marshal(map[string]any{"type": "delta", "version": 2, "baseVersion": 1})
	raw3, _ := json.Marshal(map[string]any{"type": "delta", "version": 3, "baseVersion": 2})
	q2.Enqueue(raw2, meta(t, "delta", "d1", 2, 1))
	q2.Enqueue(raw3, meta(t, "delta", "d1", 3, 2))
	q2.SetAuto(true)
	if len(seq) != 2 || seq[0] != 2 || seq[1] != 3 {
		t.Fatalf("auto flush order = %v, want [2 3]", seq)
	}
	if !q2.Auto() {
		t.Fatal("auto flag should be true")
	}
}

func TestQueueReset(t *testing.T) {
	q := NewQueue()
	q.SetAuto(false)
	q.Enqueue([]byte(`{}`), meta(t, "delta", "d1", 2, 1))
	q.Reset()
	if len(q.Packets()) != 0 || q.Snapshot().Seq != 0 {
		t.Fatal("reset should clear packets and sequence")
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var b [12]byte
	i := len(b)
	for n > 0 {
		i--
		b[i] = byte('0' + n%10)
		n /= 10
	}
	return string(b[i:])
}
