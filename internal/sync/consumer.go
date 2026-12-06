// Package sync is the canonical, testable reference implementation of the
// native-menu consumer state machine. The browser menu page runs the same
// semantics in web/assets/menu-sync.js; this Go copy is exercised by unit and
// scenario tests so the protocol rules are pinned on the Go side too.
package sync

import (
	"fmt"
	"sort"
)

// Item is one stable menu entry. ID is the stable action ID and the only
// legitimate binding key; array positions are never used for action binding.
type Item struct {
	ID         string `json:"id"`
	Label      string `json:"label"`
	Kind       string `json:"kind"` // item | separator | submenu
	Parent     string `json:"parent"`
	Order      int    `json:"order"`
	CheckGroup string `json:"checkGroup,omitempty"`
	Radio      bool   `json:"radio,omitempty"`
	Checked    bool   `json:"checked,omitempty"`
	Enabled    bool   `json:"enabled"`
	Shortcut   string `json:"shortcut,omitempty"`
}

// Snapshot is a full structural tree at one version.
type Snapshot struct {
	Type    string `json:"type"`
	DocID   string `json:"docId"`
	Version int    `json:"version"`
	Items   []Item `json:"items"`
}

// Op is one atomic structural operation inside a Delta.
type Op struct {
	Op   string `json:"op"` // upsert | remove
	Item *Item  `json:"item,omitempty"`
	ID   string `json:"id,omitempty"`
}

// Delta is a versioned incremental packet. BaseVersion is mandatory metadata:
// it is the version the ops must be applied onto.
type Delta struct {
	Type        string `json:"type"`
	DocID       string `json:"docId"`
	Version     int    `json:"version"`
	BaseVersion int    `json:"baseVersion"`
	Ops         []Op   `json:"ops"`
}

// AvailabilityUpdate is a live enabled-state patch (no structure version).
type AvailabilityUpdate struct {
	ID      string `json:"id"`
	Enabled bool   `json:"enabled"`
}

// Availability is the real-time availability channel.
type Availability struct {
	Type    string               `json:"type"`
	DocID   string               `json:"docId"`
	Updates []AvailabilityUpdate `json:"updates"`
}

// Event is a consumer state-machine occurrence (reported to the console / logs).
type Event struct {
	Kind        string   `json:"kind"`
	DocID       string   `json:"docId,omitempty"`
	HaveVersion int      `json:"haveVersion,omitempty"`
	BaseVersion int      `json:"baseVersion,omitempty"`
	Version     int      `json:"version,omitempty"`
	OpenID      string   `json:"openId,omitempty"`
	Reason      string   `json:"reason,omitempty"`
	Detail      string   `json:"detail,omitempty"`
	Errors      []string `json:"errors,omitempty"`
}

// SnapshotRequest is the outbound "please resend the full tree" frame.
type SnapshotRequest struct {
	Type        string `json:"type"`
	DocID       string `json:"docId"`
	HaveVersion int    `json:"haveVersion"`
	Reason      string `json:"reason"`
}

// Click is the context a menu click carries. Resolution always goes by ID.
type Click struct {
	Type          string `json:"type"`
	DocID         string `json:"docId"`
	OpenID        string `json:"openId"`
	ActionID      string `json:"actionId"`
	RenderVersion int    `json:"renderVersion"`
}

// Stats counts consumer decisions.
type Stats struct {
	Snapshots     int `json:"snapshots"`
	DeltasApplied int `json:"deltasApplied"`
	Gaps          int `json:"gaps"`
	Stale         int `json:"stale"`
	Availability  int `json:"availability"`
}

// Consumer is the menu-side reconciliation state machine.
//
// Concurrency: the server does not wire this type into the live data path
// (the browser runs the JS twin); tests drive it from one goroutine.
type Consumer struct {
	DocID          string
	AppliedVersion int
	Tree           map[string]Item
	Overrides      map[string]bool

	Frozen        bool
	FrozenTree    map[string]Item
	FrozenVersion int
	OpenID        string
	OpenDocID     string

	AwaitingSnapshot bool

	Events   []Event
	Requests []SnapshotRequest
	Stats    Stats
}

func NewConsumer() *Consumer {
	return &Consumer{Tree: map[string]Item{}, Overrides: map[string]bool{}}
}

// Reset returns the consumer to the empty initial state.
func (c *Consumer) Reset() {
	c.DocID = ""
	c.AppliedVersion = 0
	c.Tree = map[string]Item{}
	c.Overrides = map[string]bool{}
	c.Frozen = false
	c.FrozenTree = nil
	c.FrozenVersion = 0
	c.OpenID = ""
	c.OpenDocID = ""
	c.AwaitingSnapshot = false
	c.Events = nil
	c.Requests = nil
	c.Stats = Stats{}
}

func (c *Consumer) emit(e Event) {
	c.Events = append(c.Events, e)
}

// ValidateTree checks the structural invariants of a whole tree: every parent
// exists and every radio check group has exactly one checked member.
func ValidateTree(items map[string]Item) []string {
	var errs []string
	for id, it := range items {
		if it.Parent != "" {
			if _, ok := items[it.Parent]; !ok {
				errs = append(errs, fmt.Sprintf("item %q references missing parent %q", id, it.Parent))
			}
		}
	}
	groups := map[string][]Item{}
	for _, it := range items {
		if it.CheckGroup != "" {
			groups[it.CheckGroup] = append(groups[it.CheckGroup], it)
		}
	}
	for g, members := range groups {
		var checked int
		for _, m := range members {
			if m.Checked {
				checked++
			}
		}
		radio := false
		for _, m := range members {
			if m.Radio {
				radio = true
				break
			}
		}
		if radio && checked != 1 {
			errs = append(errs, fmt.Sprintf("radio group %q has %d checked options, want exactly 1", g, checked))
		}
	}
	sort.Strings(errs)
	return errs
}

// ApplySnapshot replaces the whole tree atomically. A snapshot is the recovery
// path for gaps / loss / reorder and for document switches.
func (c *Consumer) ApplySnapshot(snap Snapshot) bool {
	if snap.DocID == "" || snap.Items == nil {
		c.emit(Event{Kind: "snapshot-invalid", Reason: "missing docId or items"})
		return false
	}
	next := make(map[string]Item, len(snap.Items))
	for _, it := range snap.Items {
		next[it.ID] = it
	}
	if errs := ValidateTree(next); len(errs) > 0 {
		c.emit(Event{Kind: "snapshot-invariant-violation", DocID: snap.DocID, Version: snap.Version, Errors: errs})
		return false
	}
	switched := c.DocID != "" && c.DocID != snap.DocID
	c.DocID = snap.DocID
	c.Tree = next
	c.AppliedVersion = snap.Version
	c.Overrides = map[string]bool{} // snapshot carries current enabled state
	c.AwaitingSnapshot = false
	c.Stats.Snapshots++
	c.emit(Event{Kind: "snapshot-applied", DocID: snap.DocID, Version: snap.Version, Detail: fmt.Sprintf("%d items", len(next)), Reason: map[bool]string{true: "doc-switch", false: ""}[switched]})
	return true
}

// ApplyDelta applies a versioned increment only when its base matches the
// applied version. Any mismatch is a gap/reorder/loss signal: the packet is
// never hard-applied and a full snapshot is requested (coalesced).
func (c *Consumer) ApplyDelta(d Delta) (applied bool, reason string) {
	if d.DocID != c.DocID {
		c.Stats.Gaps++
		c.emit(Event{Kind: "gap-detected", DocID: d.DocID, HaveVersion: c.AppliedVersion, BaseVersion: d.BaseVersion, Version: d.Version, Reason: "doc-mismatch"})
		c.requestSnapshot(d.DocID, c.AppliedVersion, "doc-mismatch")
		return false, "doc-mismatch"
	}
	if d.BaseVersion != c.AppliedVersion {
		c.Stats.Gaps++
		c.emit(Event{Kind: "gap-detected", DocID: d.DocID, HaveVersion: c.AppliedVersion, BaseVersion: d.BaseVersion, Version: d.Version, Reason: "base-version-mismatch"})
		c.requestSnapshot(d.DocID, c.AppliedVersion, fmt.Sprintf("base v%d != current v%d", d.BaseVersion, c.AppliedVersion))
		return false, "gap"
	}
	if d.Version <= c.AppliedVersion {
		c.Stats.Stale++
		c.emit(Event{Kind: "delta-stale", DocID: d.DocID, Version: d.Version, HaveVersion: c.AppliedVersion})
		return false, "stale"
	}

	// Build the next tree as a draft and validate the complete batch BEFORE
	// committing, so a batch radio re-group can never expose two checks.
	draft := make(map[string]Item, len(c.Tree)+len(d.Ops))
	for id, it := range c.Tree {
		draft[id] = it
	}
	for _, op := range d.Ops {
		switch op.Op {
		case "upsert":
			if op.Item == nil {
				return false, "bad-op"
			}
			draft[op.Item.ID] = *op.Item
		case "remove":
			delete(draft, op.ID)
		default:
			return false, "unknown-op"
		}
	}
	if errs := ValidateTree(draft); len(errs) > 0 {
		c.emit(Event{Kind: "delta-invariant-violation", DocID: d.DocID, Version: d.Version, Errors: errs})
		c.requestSnapshot(d.DocID, c.AppliedVersion, "invariant-violation")
		return false, "invariant"
	}

	// Atomic commit: the rendered tree swaps in one step (JS is single-threaded
	// and the Go test observes only post-commit state).
	c.Tree = draft
	c.AppliedVersion = d.Version
	c.Stats.DeltasApplied++
	c.emit(Event{Kind: "delta-applied", DocID: d.DocID, Version: d.Version, BaseVersion: d.BaseVersion, Detail: fmt.Sprintf("%d ops", len(d.Ops))})
	return true, "applied"
}

func (c *Consumer) requestSnapshot(docID string, have int, reason string) {
	if !c.AwaitingSnapshot {
		c.Requests = append(c.Requests, SnapshotRequest{Type: "snapshot-request", DocID: docID, HaveVersion: have, Reason: reason})
		c.AwaitingSnapshot = true
		c.emit(Event{Kind: "snapshot-request", DocID: docID, HaveVersion: have, Reason: reason})
	}
}

// ApplyAvailability merges live enabled patches. These apply to the rendered
// view even while structure is frozen. Unknown IDs are still recorded as
// overrides and take effect once the structure containing them arrives.
func (c *Consumer) ApplyAvailability(a Availability) int {
	if a.DocID != c.DocID && c.DocID != "" {
		return 0
	}
	n := 0
	for _, u := range a.Updates {
		c.Overrides[u.ID] = u.Enabled
		n++
	}
	c.Stats.Availability += n
	c.emit(Event{Kind: "availability-applied", DocID: a.DocID, Detail: fmt.Sprintf("%d updates", n)})
	return n
}

// Open freezes the current structure for the lifetime of a menu session.
func (c *Consumer) Open(openID string) []Item {
	c.Frozen = true
	c.OpenID = openID
	c.OpenDocID = c.DocID
	c.FrozenVersion = c.AppliedVersion
	c.FrozenTree = make(map[string]Item, len(c.Tree))
	for id, it := range c.Tree {
		c.FrozenTree[id] = it
	}
	c.emit(Event{Kind: "open", OpenID: openID, DocID: c.DocID, Version: c.FrozenVersion})
	return c.RenderRows()
}

// Close unfreezes structure; the next render shows the reconciled latest tree.
func (c *Consumer) Close() string {
	old := c.OpenID
	c.Frozen = false
	c.FrozenTree = nil
	c.FrozenVersion = 0
	c.OpenID = ""
	c.OpenDocID = ""
	c.emit(Event{Kind: "close", OpenID: old})
	return old
}

// renderedMap returns the tree the user currently sees: the frozen copy while
// a menu is open, otherwise the latest reconciled tree.
func (c *Consumer) renderedMap() map[string]Item {
	if c.Frozen && c.FrozenTree != nil {
		return c.FrozenTree
	}
	return c.Tree
}

// withAvailability applies the live enabled overlay to one item.
func (c *Consumer) withAvailability(it Item) Item {
	if en, ok := c.Overrides[it.ID]; ok {
		it.Enabled = en
	}
	return it
}

// RenderRows returns the visible items in sibling order (DFS preorder by
// parent/order/id), with live availability overlaid.
func (c *Consumer) RenderRows() []Item {
	return orderedRows(c.renderedMap(), c.withAvailability)
}

// LatestRows returns the reconciled (non-frozen) tree rows, availability overlaid.
func (c *Consumer) LatestRows() []Item {
	return orderedRows(c.Tree, c.withAvailability)
}

// Click resolves an action by stable ID inside the CURRENTLY RENDERED tree
// (the frozen snapshot while open). It never indexes an array.
func (c *Consumer) Click(actionID string) (Click, bool) {
	if !c.Frozen || c.OpenID == "" {
		return Click{}, false
	}
	rm := c.renderedMap()
	it, ok := rm[actionID]
	if !ok {
		return Click{}, false
	}
	_ = it
	return Click{
		Type:          "click",
		DocID:         c.OpenDocID,
		OpenID:        c.OpenID,
		ActionID:      actionID,
		RenderVersion: c.FrozenVersion,
	}, true
}

// RadioStatus describes every radio check group in a tree.
type RadioStatus struct {
	Group   string   `json:"group"`
	Checked []string `json:"checked"`
	Count   int      `json:"count"`
	OK      bool     `json:"ok"`
}

// RadioStatus returns the invariant status of the currently rendered tree.
func (c *Consumer) RadioStatus() []RadioStatus {
	m := c.renderedMap()
	groups := map[string][]Item{}
	for _, it := range m {
		if it.CheckGroup != "" {
			groups[it.CheckGroup] = append(groups[it.CheckGroup], it)
		}
	}
	out := make([]RadioStatus, 0, len(groups))
	for g, members := range groups {
		radio := false
		var checked []string
		for _, mem := range members {
			if mem.Radio {
				radio = true
			}
			if mem.Checked {
				checked = append(checked, mem.ID)
			}
		}
		if !radio {
			continue
		}
		sort.Strings(checked)
		out = append(out, RadioStatus{Group: g, Checked: checked, Count: len(checked), OK: len(checked) == 1})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Group < out[j].Group })
	return out
}

// orderedRows produces a deterministic DFS ordering: root siblings sorted by
// (Order, ID), then each parent's children in the same order. Separators are
// included as rows.
func orderedRows(m map[string]Item, overlay func(Item) Item) []Item {
	children := map[string][]Item{}
	var roots []Item
	for _, it := range m {
		if it.Parent == "" {
			roots = append(roots, it)
		} else {
			children[it.Parent] = append(children[it.Parent], it)
		}
	}
	sortItems := func(xs []Item) {
		sort.SliceStable(xs, func(i, j int) bool {
			if xs[i].Order != xs[j].Order {
				return xs[i].Order < xs[j].Order
			}
			return xs[i].ID < xs[j].ID
		})
	}
	sortItems(roots)
	for p := range children {
		sortItems(children[p])
	}
	var out []Item
	var walk func(it Item)
	walk = func(it Item) {
		out = append(out, overlay(it))
		for _, ch := range children[it.ID] {
			walk(ch)
		}
	}
	for _, r := range roots {
		walk(r)
	}
	return out
}

// SiblingIDs returns the ordered IDs of a parent's children in a given map
// (parent "" means root level). Useful for tests and the counterexample case.
func SiblingIDs(m map[string]Item, parent string) []string {
	var xs []Item
	for _, it := range m {
		if it.Parent == parent {
			xs = append(xs, it)
		}
	}
	sort.SliceStable(xs, func(i, j int) bool {
		if xs[i].Order != xs[j].Order {
			return xs[i].Order < xs[j].Order
		}
		return xs[i].ID < xs[j].ID
	})
	ids := make([]string, len(xs))
	for i, x := range xs {
		ids[i] = x.ID
	}
	return ids
}
