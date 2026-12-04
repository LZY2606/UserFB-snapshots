// Package model implements the authoritative component-hierarchy selection
// model: stable node identity, lazy children, intent propagation, moves and
// version-stamped asynchronous child replies.
package model

import (
	"errors"
	"fmt"
	"sort"
)

// Intent is the explicit selection intent recorded on a node.
type Intent string

const (
	// IntentInherit means the node follows the nearest ancestor intent.
	IntentInherit Intent = "inherit"
	// IntentInclude explicitly includes the node and all of its descendants
	// (current and future), subject to descendant overrides.
	IntentInclude Intent = "include"
	// IntentExclude explicitly excludes the node and all of its descendants
	// (current and future), subject to descendant overrides.
	IntentExclude Intent = "exclude"
)

// State is the effective, displayed selection state of a node.
type State string

const (
	StateAll     State = "all"     // fully selected
	StateNone    State = "none"    // fully unselected
	StatePartial State = "partial" // some known descendants differ
	StateUnknown State = "unknown" // unloaded descendants, scope not enumerable
)

// Node is one component in the hierarchy. IDs are stable for the component's
// lifetime and never reused after a move; parent links describe the current
// relationship and are versioned.
type Node struct {
	ID          string   `json:"id"`
	ParentID    string   `json:"parentId,omitempty"`
	Name        string   `json:"name"`
	Kind        string   `json:"kind"`
	HasChildren bool     `json:"hasChildren"`
	Loaded      bool     `json:"loaded"`
	Children    []string `json:"children"`
	// RelVersion is the parent relationship version under which this child was
	// attached. It changes on every move and lets stale async replies be
	// recognised.
	RelVersion int `json:"relVersion"`
}

// PendingReply is a held child-load response. The test harness (or a human at
// the browser) decides when to release, reject or invalidate it.
type PendingReply struct {
	Token      string      `json:"token"`
	NodeID     string      `json:"nodeId"`
	RelVersion int         `json:"relVersion"`
	ChildIDs   []string    `json:"childIds"`
	Status     string      `json:"status"` // pending | released | rejected | invalidated
	Specs      []ChildSpec `json:"specs,omitempty"`
}

// ChildSpec is the deferred creation payload for one not-yet-attached child.
type ChildSpec struct {
	ID          string `json:"id"`
	Name        string `json:"name"`
	Kind        string `json:"kind"`
	HasChildren bool   `json:"hasChildren"`
}

// ExportMember is one known member of the exported selection.
type ExportMember struct {
	ID       string `json:"id"`
	Name     string `json:"name"`
	ParentID string `json:"parentId,omitempty"`
	State    State  `json:"state"`
}

// ExportedSelection is the export artifact. It carries the underlying intents
// plus only the known member set; unknown (never loaded) descendants are
// reported separately and are never claimed as enumerated members.
type ExportedSelection struct {
	Intents       []IntentRecord `json:"intents"`
	Included      []ExportMember `json:"included"`
	Excluded      []ExportMember `json:"excluded"`
	UnknownScopes []UnknownScope `json:"unknownScopes"`
	KnownComplete bool           `json:"knownComplete"`
	TotalKnown    int            `json:"totalKnown"`
}

// IntentRecord is one persisted explicit intent.
type IntentRecord struct {
	NodeID string `json:"nodeId"`
	Intent Intent `json:"intent"`
}

// UnknownScope describes a subtree whose full membership is not known.
type UnknownScope struct {
	NodeID     string `json:"nodeId"`
	Name       string `json:"name"`
	Effective  State  `json:"effective"`
	HasPending bool   `json:"hasPending"`
}

// Snapshot is the full serializable state, used for persistence/reopen.
type Snapshot struct {
	Nodes       map[string]*Node         `json:"nodes"`
	RootIDs     []string                 `json:"rootIds"`
	Intents     map[string]Intent        `json:"intents"`
	RelVersions map[string]int           `json:"relVersions"`
	Pending     map[string]*PendingReply `json:"pending"`
	NextToken   int                      `json:"nextToken"`
}

// Model is the in-memory authoritative state.
type Model struct {
	nodes       map[string]*Node
	roots       []string
	intents     map[string]Intent
	relVersions map[string]int
	pending     map[string]*PendingReply
	nextToken   int
}

// New creates an empty model.
func New() *Model {
	return &Model{
		nodes:       map[string]*Node{},
		intents:     map[string]Intent{},
		relVersions: map[string]int{},
		pending:     map[string]*PendingReply{},
	}
}

// ErrNotFound is returned when a node id does not exist.
var ErrNotFound = errors.New("node not found")

func (m *Model) node(id string) (*Node, error) {
	n, ok := m.nodes[id]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrNotFound, id)
	}
	return n, nil
}

// AddRoot creates a root component.
func (m *Model) AddRoot(id, name, kind string, hasChildren bool) (*Node, error) {
	if _, exists := m.nodes[id]; exists {
		return nil, fmt.Errorf("duplicate node id: %s", id)
	}
	n := &Node{ID: id, Name: name, Kind: kind, HasChildren: hasChildren}
	m.nodes[id] = n
	m.roots = append(m.roots, id)
	return n, nil
}

// AddChild registers a child under parent. Stable id is supplied by the
// caller (component identity survives moves).
func (m *Model) AddChild(parentID, id, name, kind string, hasChildren bool) (*Node, error) {
	p, err := m.node(parentID)
	if err != nil {
		return nil, err
	}
	if _, exists := m.nodes[id]; exists {
		return nil, fmt.Errorf("duplicate node id: %s", id)
	}
	n := &Node{
		ID:          id,
		ParentID:    parentID,
		Name:        name,
		Kind:        kind,
		HasChildren: hasChildren,
		RelVersion:  m.relVersions[parentID],
	}
	m.nodes[id] = n
	p.Children = append(p.Children, id)
	p.HasChildren = true
	return n, nil
}

// Get returns a copy of a node.
func (m *Model) Get(id string) (*Node, error) {
	n, err := m.node(id)
	if err != nil {
		return nil, err
	}
	cp := *n
	cp.Children = append([]string(nil), n.Children...)
	return &cp, nil
}

// RootIDs returns the root order.
func (m *Model) RootIDs() []string { return append([]string(nil), m.roots...) }

// Children returns the known child ids of a node.
func (m *Model) Children(id string) ([]string, error) {
	n, err := m.node(id)
	if err != nil {
		return nil, err
	}
	return append([]string(nil), n.Children...), nil
}

// RequestChildren simulates expanding a node. It returns a held reply token;
// the child payload is supplied later via ResolveChildren and only attached by
// ReleasePending. While held the node's subtree is an unknown scope.
func (m *Model) RequestChildren(id string) (string, error) {
	n, err := m.node(id)
	if err != nil {
		return "", err
	}
	if !n.HasChildren {
		return "", fmt.Errorf("node %s has no children", id)
	}
	m.nextToken++
	tok := fmt.Sprintf("tok-%d", m.nextToken)
	m.pending[tok] = &PendingReply{
		Token:      tok,
		NodeID:     id,
		RelVersion: m.relVersions[id],
		Status:     "pending",
	}
	return tok, nil
}

// ResolveChildren supplies the child payload for a held request. It does not
// mutate the tree; nodes are instantiated and attached only on
// ReleasePending, and only if the parent relationship version still matches.
func (m *Model) ResolveChildren(token string, specs []ChildSpec) error {
	p, ok := m.pending[token]
	if !ok {
		return fmt.Errorf("unknown token: %s", token)
	}
	if p.Status != "pending" {
		return fmt.Errorf("token %s already %s", token, p.Status)
	}
	p.Specs = append([]ChildSpec(nil), specs...)
	p.ChildIDs = make([]string, 0, len(specs))
	for _, s := range specs {
		p.ChildIDs = append(p.ChildIDs, s.ID)
	}
	return nil
}

// PendingList returns copies of all held replies.
func (m *Model) PendingList() []PendingReply {
	out := make([]PendingReply, 0, len(m.pending))
	for _, p := range m.pending {
		cp := *p
		cp.ChildIDs = append([]string(nil), p.ChildIDs...)
		out = append(out, cp)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Token < out[j].Token })
	return out
}

// ReleasePending attaches a held child reply. Stale replies (the parent moved
// or its relationship version changed) are rejected and never instantiate or
// re-attach nodes.
func (m *Model) ReleasePending(token string) (attached bool, err error) {
	p, ok := m.pending[token]
	if !ok {
		return false, fmt.Errorf("unknown token: %s", token)
	}
	if p.Status != "pending" {
		return false, fmt.Errorf("token %s already %s", token, p.Status)
	}
	n, exists := m.nodes[p.NodeID]
	// Version binding: a reply is valid only against the exact parent
	// relationship version it was requested under.
	if !exists || m.relVersions[p.NodeID] != p.RelVersion {
		p.Status = "invalidated"
		return false, nil
	}
	for _, s := range p.Specs {
		if existing, ok := m.nodes[s.ID]; ok {
			// The component already exists (e.g. it moved away while the reply
			// was held). Only keep it when this parent is still its current
			// parent under the matching relationship version; never re-hang a
			// moved node back onto the old parent.
			if existing.ParentID == p.NodeID && existing.RelVersion == p.RelVersion {
				n.Children = append(n.Children, s.ID)
			}
			continue
		}
		child, err := m.AddChild(p.NodeID, s.ID, s.Name, s.Kind, s.HasChildren)
		if err != nil {
			p.Status = "invalidated"
			return false, err
		}
		child.RelVersion = p.RelVersion
	}
	n.Loaded = true
	p.Status = "released"
	return true, nil
}

// RejectPending discards a held reply (e.g. simulated load failure).
func (m *Model) RejectPending(token string) error {
	p, ok := m.pending[token]
	if !ok {
		return fmt.Errorf("unknown token: %s", token)
	}
	p.Status = "rejected"
	return nil
}

// MarkLoaded marks a node's children as loaded without a pending round trip
// (used by reopen and by directly seeded trees).
func (m *Model) MarkLoaded(id string) error {
	n, err := m.node(id)
	if err != nil {
		return err
	}
	n.Loaded = true
	return nil
}

// SetIntent records an explicit include/exclude, or clears it back to inherit.
func (m *Model) SetIntent(id string, intent Intent) error {
	if _, err := m.node(id); err != nil {
		return err
	}
	switch intent {
	case IntentInclude, IntentExclude:
		m.intents[id] = intent
	case IntentInherit:
		delete(m.intents, id)
	default:
		return fmt.Errorf("unknown intent: %s", intent)
	}
	return nil
}

// effectiveIntent walks ancestors to resolve inherited intent.
func (m *Model) effectiveIntent(id string) Intent {
	cur := id
	for {
		if v, ok := m.intents[cur]; ok {
			return v
		}
		n, ok := m.nodes[cur]
		if !ok || n.ParentID == "" {
			return IntentExclude // default: nothing selected
		}
		cur = n.ParentID
	}
}

// EffectiveIntent returns the resolved include/exclude for a node.
func (m *Model) EffectiveIntent(id string) (Intent, error) {
	if _, err := m.node(id); err != nil {
		return "", err
	}
	return m.effectiveIntent(id), nil
}

// hasPending reports whether any held reply targets this node.
func (m *Model) hasPending(id string) bool {
	for _, p := range m.pending {
		if p.NodeID == id && p.Status == "pending" {
			return true
		}
	}
	return false
}

// EffectiveState computes the display state for a node.
//
//   - all/none: the node and every known descendant share one effective intent
//     AND no include-scoped unloaded/pending branch leaves the selection
//     partially unknown;
//   - partial: loaded descendants disagree;
//   - unknown: an included branch has descendants that have never been loaded
//     (or a reply is still held), so its selected membership cannot be
//     enumerated — it is never claimed as fully selected. An unloaded branch
//     under an excluding intent is deterministically "none", not unknown.
func (m *Model) EffectiveState(id string) (State, error) {
	if _, err := m.node(id); err != nil {
		return "", err
	}
	eff := m.effectiveIntent(id)
	hasDiff, hasUnknownInclude := m.scanSubtree(id)
	if hasUnknownInclude {
		return StateUnknown, nil
	}
	if hasDiff {
		return StatePartial, nil
	}
	if eff == IntentInclude {
		return StateAll, nil
	}
	return StateNone, nil
}

// scanSubtree reports (a) known nodes whose effective intent differs from the
// subtree root's, and (b) unloaded/pending branches whose effective intent is
// include — those are the only branches whose membership is genuinely unknown.
func (m *Model) scanSubtree(root string) (hasDiff, hasUnknownInclude bool) {
	rootEff := m.effectiveIntent(root)
	var walk func(id string)
	walk = func(id string) {
		n := m.nodes[id]
		if m.effectiveIntent(id) != rootEff {
			hasDiff = true
		}
		if n.HasChildren {
			if (!n.Loaded || m.hasPending(id)) && m.effectiveIntent(id) == IntentInclude {
				hasUnknownInclude = true
			}
			for _, c := range n.Children {
				walk(c)
			}
		}
	}
	walk(root)
	return
}

// Move reparents a node. The node keeps its stable id and its own explicit
// intent; only the relationship changes, bumping both parent relationship
// versions so any in-flight replies from the old relationship go stale.
func (m *Model) Move(nodeID, newParentID string) error {
	n, err := m.node(nodeID)
	if err != nil {
		return err
	}
	if newParentID != "" {
		if _, err := m.node(newParentID); err != nil {
			return err
		}
		if newParentID == nodeID || m.isDescendant(newParentID, nodeID) {
			return fmt.Errorf("cannot move %s under its own descendant %s", nodeID, newParentID)
		}
	}
	oldParent := n.ParentID
	if oldParent == newParentID {
		return nil
	}
	if oldParent != "" {
		op := m.nodes[oldParent]
		op.Children = removeString(op.Children, nodeID)
		m.relVersions[oldParent]++
	} else {
		m.roots = removeString(m.roots, nodeID)
	}
	n.ParentID = newParentID
	if newParentID != "" {
		np := m.nodes[newParentID]
		np.Children = append(np.Children, nodeID)
		m.relVersions[newParentID]++
		n.RelVersion = m.relVersions[newParentID]
	}
	// Held replies keep their token and stay pending; they are bound to the
	// relationship version captured at request time and will be invalidated on
	// release instead of re-attaching moved nodes.
	return nil
}

func (m *Model) isDescendant(maybeDesc, ancestor string) bool {
	cur := maybeDesc
	for cur != "" {
		n, ok := m.nodes[cur]
		if !ok {
			return false
		}
		if n.ParentID == ancestor {
			return true
		}
		cur = n.ParentID
	}
	return false
}

func removeString(s []string, v string) []string {
	out := s[:0]
	for _, x := range s {
		if x != v {
			out = append(out, x)
		}
	}
	return out
}

// Export produces the intent + known-member export. Unknown subtrees are
// listed separately and are never counted as enumerated members.
func (m *Model) Export() ExportedSelection {
	out := ExportedSelection{
		KnownComplete: true,
		Intents:       []IntentRecord{},
		Included:      []ExportMember{},
		Excluded:      []ExportMember{},
		UnknownScopes: []UnknownScope{},
	}
	intentIDs := make([]string, 0, len(m.intents))
	for id := range m.intents {
		intentIDs = append(intentIDs, id)
	}
	sort.Strings(intentIDs)
	for _, id := range intentIDs {
		out.Intents = append(out.Intents, IntentRecord{NodeID: id, Intent: m.intents[id]})
	}
	ids := make([]string, 0, len(m.nodes))
	for id := range m.nodes {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	for _, id := range ids {
		n := m.nodes[id]
		st, _ := m.EffectiveState(id)
		eff := m.effectiveIntent(id)
		member := ExportMember{ID: id, Name: n.Name, ParentID: n.ParentID, State: st}
		if eff == IntentInclude {
			out.Included = append(out.Included, member)
		} else {
			out.Excluded = append(out.Excluded, member)
		}
		out.TotalKnown++
		if n.HasChildren && (!n.Loaded || m.hasPending(id)) && eff == IntentInclude {
			out.KnownComplete = false
			out.UnknownScopes = append(out.UnknownScopes, UnknownScope{
				NodeID:     id,
				Name:       n.Name,
				Effective:  st,
				HasPending: m.hasPending(id),
			})
		}
	}
	return out
}

// Snapshot serializes the whole model for persistence.
func (m *Model) Snapshot() Snapshot {
	snap := Snapshot{
		Nodes:       map[string]*Node{},
		RootIDs:     append([]string(nil), m.roots...),
		Intents:     map[string]Intent{},
		RelVersions: map[string]int{},
		Pending:     map[string]*PendingReply{},
		NextToken:   m.nextToken,
	}
	for id, n := range m.nodes {
		cp := *n
		cp.Children = append([]string(nil), n.Children...)
		snap.Nodes[id] = &cp
	}
	for id, v := range m.intents {
		snap.Intents[id] = v
	}
	for id, v := range m.relVersions {
		snap.RelVersions[id] = v
	}
	for tok, p := range m.pending {
		cp := *p
		cp.ChildIDs = append([]string(nil), p.ChildIDs...)
		snap.Pending[tok] = &cp
	}
	return snap
}

// Restore rebuilds a model from a snapshot.
func Restore(snap Snapshot) *Model {
	m := New()
	m.roots = append([]string(nil), snap.RootIDs...)
	m.nextToken = snap.NextToken
	for id, n := range snap.Nodes {
		cp := *n
		cp.Children = append([]string(nil), n.Children...)
		m.nodes[id] = &cp
	}
	for id, v := range snap.Intents {
		m.intents[id] = v
	}
	for id, v := range snap.RelVersions {
		m.relVersions[id] = v
	}
	for tok, p := range snap.Pending {
		cp := *p
		cp.ChildIDs = append([]string(nil), p.ChildIDs...)
		m.pending[tok] = &cp
	}
	return m
}
