package sync

import (
	"testing"
)

func testItem(id, label string, order int, extra func(*Item)) Item {
	it := Item{ID: id, Label: label, Kind: "item", Enabled: true, Order: order}
	if extra != nil {
		extra(&it)
	}
	return it
}

func radioItems(group string, checkedID string) []Item {
	mk := func(id, label string, order int, checked bool) Item {
		return testItem(id, label, order, func(it *Item) {
			it.CheckGroup = group
			it.Radio = true
			it.Checked = checked
		})
	}
	return []Item{mk(group+".a", "A", 0, checkedID == group+".a"), mk(group+".b", "B", 1, checkedID == group+".b")}
}

func TestApplySnapshotAndGapRejection(t *testing.T) {
	c := NewConsumer()
	snap := Snapshot{Type: "snapshot", DocID: "d1", Version: 5, Items: []Item{
		testItem("a", "A", 0, nil),
		testItem("b", "B", 1, nil),
	}}
	if !c.ApplySnapshot(snap) {
		t.Fatal("snapshot v5 should apply")
	}
	if c.AppliedVersion != 5 || c.DocID != "d1" {
		t.Fatalf("state = doc %s v%d", c.DocID, c.AppliedVersion)
	}

	// The exact abstract case: current=5, delta base=3 next=4.
	ok, reason := c.ApplyDelta(Delta{
		Type: "delta", DocID: "d1", Version: 4, BaseVersion: 3,
		Ops: []Op{{Op: "upsert", Item: &Item{ID: "intruder", Label: "x", Enabled: true}}},
	})
	if ok {
		t.Fatal("out-of-chain delta must not apply")
	}
	if reason != "gap" {
		t.Fatalf("reason = %q, want gap", reason)
	}
	if c.AppliedVersion != 5 {
		t.Fatalf("version changed to %d", c.AppliedVersion)
	}
	if _, exists := c.Tree["intruder"]; exists {
		t.Fatal("rejected packet payload entered the tree")
	}
	if len(c.Requests) != 1 || c.Requests[0].HaveVersion != 5 || c.Requests[0].DocID != "d1" {
		t.Fatalf("snapshot request = %+v", c.Requests)
	}
	if !c.AwaitingSnapshot {
		t.Fatal("awaiting snapshot flag should be set")
	}

	// Coalesced second gap does not spam requests.
	_, _ = c.ApplyDelta(Delta{Type: "delta", DocID: "d1", Version: 9, BaseVersion: 8})
	if len(c.Requests) != 1 {
		t.Fatalf("snapshot requests should coalesce, got %d", len(c.Requests))
	}

	// Snapshot recovery.
	rec := Snapshot{Type: "snapshot", DocID: "d1", Version: 6, Items: []Item{
		testItem("a", "A", 0, nil), testItem("b", "B", 1, nil), testItem("c", "C", 2, nil),
	}}
	if !c.ApplySnapshot(rec) {
		t.Fatal("recovery snapshot should apply")
	}
	if c.AppliedVersion != 6 || c.AwaitingSnapshot {
		t.Fatalf("after recovery v=%d awaiting=%v", c.AppliedVersion, c.AwaitingSnapshot)
	}
}

func TestChainedDeltaAtomicRadioBatch(t *testing.T) {
	c := NewConsumer()
	c.ApplySnapshot(Snapshot{DocID: "d1", Version: 1, Items: radioItems("mode", "mode.a")})
	if st := c.RadioStatus(); len(st) != 1 || st[0].Count != 1 || st[0].Checked[0] != "mode.a" {
		t.Fatalf("initial radio status = %+v", st)
	}

	// Batch switch: both check bits in one delta.
	ok, reason := c.ApplyDelta(Delta{
		DocID: "d1", Version: 2, BaseVersion: 1,
		Ops: []Op{
			{Op: "upsert", Item: &Item{ID: "mode.a", Label: "A", Enabled: true, Order: 0, CheckGroup: "mode", Radio: true, Checked: false}},
			{Op: "upsert", Item: &Item{ID: "mode.b", Label: "B", Enabled: true, Order: 1, CheckGroup: "mode", Radio: true, Checked: true}},
		},
	})
	if !ok {
		t.Fatalf("batch delta failed: %s", reason)
	}
	st := c.RadioStatus()
	if st[0].Count != 1 || st[0].Checked[0] != "mode.b" || !st[0].OK {
		t.Fatalf("post-batch radio = %+v", st)
	}
	if errs := ValidateTree(c.Tree); len(errs) != 0 {
		t.Fatalf("tree invariant errors: %v", errs)
	}
}

func TestRadioInvariantRejectsBadBatch(t *testing.T) {
	c := NewConsumer()
	c.ApplySnapshot(Snapshot{DocID: "d1", Version: 1, Items: radioItems("mode", "mode.a")})
	// A malformed delta that leaves two checks (simulating a non-atomic apply).
	ok, reason := c.ApplyDelta(Delta{
		DocID: "d1", Version: 2, BaseVersion: 1,
		Ops: []Op{
			{Op: "upsert", Item: &Item{ID: "mode.b", Label: "B", Enabled: true, Order: 1, CheckGroup: "mode", Radio: true, Checked: true}},
		},
	})
	if ok || reason != "invariant" {
		t.Fatalf("bad batch should be rejected with invariant, got ok=%v reason=%s", ok, reason)
	}
	if c.AppliedVersion != 1 {
		t.Fatal("rejected delta must not advance version")
	}
	if c.Tree["mode.a"].Checked != true || c.Tree["mode.b"].Checked != false {
		t.Fatal("committed tree must remain at the last valid version")
	}
	if len(c.Requests) != 1 {
		t.Fatal("invariant failure should trigger snapshot request")
	}
}

func TestFreezeAndIDBinding(t *testing.T) {
	c := NewConsumer()
	c.ApplySnapshot(Snapshot{DocID: "d1", Version: 1, Items: []Item{
		testItem("a", "A", 0, nil),
		testItem("b", "B", 1, nil),
	}})
	rows := c.Open("open-1")
	if ids := idsOf(rows); len(ids) != 2 || ids[0] != "a" || ids[1] != "b" {
		t.Fatalf("frozen rows = %v", ids)
	}

	// Reorder while open.
	c.ApplyDelta(Delta{
		DocID: "d1", Version: 2, BaseVersion: 1,
		Ops: []Op{
			{Op: "upsert", Item: &Item{ID: "b", Label: "B", Enabled: true, Order: 0}},
			{Op: "upsert", Item: &Item{ID: "a", Label: "A", Enabled: true, Order: 1}},
		},
	})
	if got := SiblingIDs(c.Tree, ""); len(got) != 2 || got[0] != "b" {
		t.Fatalf("latest order = %v, want [b a]", got)
	}
	if got := SiblingIDs(c.FrozenTree, ""); got[0] != "a" {
		t.Fatalf("frozen order = %v, want [a b]", got)
	}
	rendered := c.RenderRows()
	if rendered[0].ID != "a" || rendered[1].ID != "b" {
		t.Fatalf("rendered frozen order = %v", idsOf(rendered))
	}

	// Click resolves by ID inside the frozen tree — original index 0 is still a.
	click, ok := c.Click("a")
	if !ok {
		t.Fatal("click on frozen id a should resolve")
	}
	if click.ActionID != "a" || click.OpenID != "open-1" || click.DocID != "d1" || click.RenderVersion != 1 {
		t.Fatalf("click context = %+v", click)
	}
	if _, ok := c.Click("deleted-later"); ok {
		t.Fatal("unknown id must not resolve")
	}

	// Live availability overlay applies to frozen rows.
	c.ApplyAvailability(Availability{DocID: "d1", Updates: []AvailabilityUpdate{{ID: "a", Enabled: false}}})
	if c.RenderRows()[0].Enabled {
		t.Fatal("availability patch should disable frozen row a live")
	}

	// Close unfreezes to latest order.
	c.Close()
	after := c.RenderRows()
	if after[0].ID != "b" || after[1].ID != "a" {
		t.Fatalf("after close order = %v", idsOf(after))
	}
	if c.RenderRows()[1].Enabled != false {
		t.Fatal("availability overlay persists after close")
	}
}

func TestDocMismatchDeltaRequestsSnapshot(t *testing.T) {
	c := NewConsumer()
	c.ApplySnapshot(Snapshot{DocID: "doc-a", Version: 1, Items: []Item{testItem("a", "A", 0, nil)}})
	ok, reason := c.ApplyDelta(Delta{DocID: "doc-b", Version: 1, BaseVersion: 0})
	if ok || reason != "doc-mismatch" {
		t.Fatalf("cross-doc delta ok=%v reason=%s", ok, reason)
	}
	if len(c.Requests) != 1 || c.Requests[0].DocID != "doc-b" {
		t.Fatalf("request = %+v", c.Requests)
	}
}

func idsOf(xs []Item) []string {
	out := make([]string, len(xs))
	for i, x := range xs {
		out[i] = x.ID
	}
	return out
}
