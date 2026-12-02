package audit

import (
	"errors"
	"sort"
	"sync"
)

// RuleStatus classifies how one logical rule's ordered match set changed
// between the previous confirmed snapshot and a fresh candidate.
type RuleStatus string

const (
	// RuleUnchanged: same ordered match set.
	RuleUnchanged RuleStatus = "unchanged"
	// RuleOrderChanged: same membership, different order.
	RuleOrderChanged RuleStatus = "order-changed"
	// RuleSetChanged: membership changed (including an empty rule that
	// gained matches).
	RuleSetChanged RuleStatus = "match-set-changed"
	// RuleStillEmpty: the rule had zero matches in both snapshots and
	// its Include line remains in scope.
	RuleStillEmpty RuleStatus = "still-empty"
	// RuleAdded: rule appears only in the candidate.
	RuleAdded RuleStatus = "rule-added"
	// RuleRemoved: rule appears only in the previous snapshot.
	RuleRemoved RuleStatus = "rule-removed"
)

// LeafStatus classifies a canonical leaf between snapshots.
type LeafStatus string

const (
	LeafUnchanged      LeafStatus = "unchanged"
	LeafContentChanged LeafStatus = "content-changed"
	LeafAdded          LeafStatus = "leaf-added"
	LeafRemoved        LeafStatus = "leaf-removed"
)

// RuleChange is the per-rule re-audit result.
type RuleChange struct {
	Rule       string
	Status     RuleStatus
	OldParent  string
	OldLine    int
	NewParent  string
	NewLine    int
	OldMatches []string
	NewMatches []string
}

// LeafChange is the per-leaf content re-audit result.
type LeafChange struct {
	Name    string
	Status  LeafStatus
	OldSHA  string
	NewSHA  string
	OldSize int
	NewSize int
}

// ReauditReport is the result of the second entry point.
//
// When the candidate could not be built (read failure, cycle or limit),
// Next is nil, BuildError/Issues describe every retained reason and the
// Previous snapshot remains fully queryable. A successful report always
// carries both Previous and the confirmed Next snapshot.
type ReauditReport struct {
	Previous *Snapshot
	Next     *Snapshot

	Rules  []RuleChange
	Leaves []LeafChange

	// Issues and BuildError are populated when the candidate build failed.
	Issues     []Issue
	BuildError *BuildError

	// Changed is true when at least one leaf content or rule match set
	// differed (order included).
	Changed bool
}

// Reaudit is the re-check entry point: it builds a fresh candidate from
// l using the previous snapshot's main name and options, then compares
// the two confirmed objects.
//
// The previous snapshot is never modified or invalidated; callers keep
// querying it after a detected change. On build failure the returned
// error is a *BuildError and report.Next is nil; the caller's published
// snapshot must stay as Previous.
func Reaudit(previous *Snapshot, l Loader, opts ...Option) (*ReauditReport, error) {
	if previous == nil {
		return nil, errors.New("audit: Reaudit requires a previous snapshot")
	}
	if l == nil {
		return nil, errors.New("audit: nil Loader must be supplied")
	}
	o := applyOptions(previous.options, opts)
	next, err := buildSnapshot(previous.MainName, l, o)
	report := &ReauditReport{Previous: previous}
	if err != nil {
		if be, ok := AsBuildError(err); ok {
			report.BuildError = be
			report.Issues = append([]Issue(nil), be.Issues...)
		}
		return report, err
	}
	report.Next = next
	diffSnapshots(previous, next, report)
	return report, nil
}

func diffSnapshots(old, next *Snapshot, report *ReauditReport) {
	// Rules are identified by their logical rule text (the key handed
	// to Loader.MatchSet). Locations are recorded for the page.
	oldRules := make(map[string]*RuleRecord, len(old.Rules))
	for _, r := range old.Rules {
		oldRules[r.Rule] = r
	}
	newRules := make(map[string]*RuleRecord, len(next.Rules))
	for _, r := range next.Rules {
		newRules[r.Rule] = r
	}

	ruleNames := make(map[string]struct{})
	for _, r := range old.Rules {
		ruleNames[r.Rule] = struct{}{}
	}
	for _, r := range next.Rules {
		ruleNames[r.Rule] = struct{}{}
	}
	for name := range ruleNames {
		or, inOld := oldRules[name]
		nr, inNew := newRules[name]
		ch := RuleChange{Rule: name}
		switch {
		case inOld && inNew:
			ch.OldParent, ch.OldLine = or.Parent, or.Line
			ch.NewParent, ch.NewLine = nr.Parent, nr.Line
			ch.OldMatches = append([]string(nil), or.Matches...)
			ch.NewMatches = append([]string(nil), nr.Matches...)
			switch classifyMatches(or.Matches, nr.Matches) {
			case matchSame:
				ch.Status = RuleUnchanged
			case matchEmptyBoth:
				ch.Status = RuleStillEmpty
			case matchOrder:
				ch.Status = RuleOrderChanged
				report.Changed = true
			case matchSet:
				ch.Status = RuleSetChanged
				report.Changed = true
			}
		case inNew:
			ch.Status = RuleAdded
			ch.NewParent, ch.NewLine = nr.Parent, nr.Line
			ch.NewMatches = append([]string(nil), nr.Matches...)
			report.Changed = true
		case inOld:
			ch.Status = RuleRemoved
			ch.OldParent, ch.OldLine = or.Parent, or.Line
			ch.OldMatches = append([]string(nil), or.Matches...)
			report.Changed = true
		}
		report.Rules = append(report.Rules, ch)
	}
	sort.Slice(report.Rules, func(i, j int) bool { return report.Rules[i].Rule < report.Rules[j].Rule })

	// Leaves are identified by canonical name; content change is a
	// digest mismatch under the same name.
	leafNames := make(map[string]struct{})
	for name := range old.Leaves {
		leafNames[name] = struct{}{}
	}
	for name := range next.Leaves {
		leafNames[name] = struct{}{}
	}
	for name := range leafNames {
		ol, inOld := old.Leaves[name]
		nl, inNew := next.Leaves[name]
		ch := LeafChange{Name: name}
		switch {
		case inOld && inNew:
			ch.OldSHA, ch.NewSHA = ol.SHA256, nl.SHA256
			ch.OldSize, ch.NewSize = ol.Size, nl.Size
			if ol.SHA256 != nl.SHA256 {
				ch.Status = LeafContentChanged
				report.Changed = true
			} else {
				ch.Status = LeafUnchanged
			}
		case inNew:
			ch.Status = LeafAdded
			ch.NewSHA = nl.SHA256
			ch.NewSize = nl.Size
			report.Changed = true
		case inOld:
			ch.Status = LeafRemoved
			ch.OldSHA = ol.SHA256
			ch.OldSize = ol.Size
			report.Changed = true
		}
		report.Leaves = append(report.Leaves, ch)
	}
	sort.Slice(report.Leaves, func(i, j int) bool { return report.Leaves[i].Name < report.Leaves[j].Name })
}

type matchClass int

const (
	matchSame matchClass = iota
	matchEmptyBoth
	matchOrder
	matchSet
)

func classifyMatches(oldM, newM []string) matchClass {
	if len(oldM) == 0 && len(newM) == 0 {
		return matchEmptyBoth
	}
	if equalOrdered(oldM, newM) {
		return matchSame
	}
	if equalMultiset(oldM, newM) {
		return matchOrder
	}
	return matchSet
}

func equalOrdered(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func equalMultiset(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	counts := make(map[string]int, len(a))
	for _, x := range a {
		counts[x]++
	}
	for _, x := range b {
		counts[x]--
		if counts[x] < 0 {
			return false
		}
	}
	return true
}

// Registry holds the currently published snapshot and the published
// history. It is the publication boundary: a failed Reaudit never
// replaces Current, so the page and callers keep querying the last
// confirmed snapshot. All methods are safe for concurrent use.
type Registry struct {
	mu       sync.RWMutex
	mainName string
	loader   Loader
	options  Options

	current   *Snapshot
	published []*Snapshot
}

// NewRegistry creates a Registry for mainName backed by l.
func NewRegistry(mainName string, l Loader, opts ...Option) *Registry {
	return &Registry{
		mainName: mainName,
		loader:   l,
		options:  applyOptions(Options{}, opts),
	}
}

// Generate runs the generation entry point and, on success, publishes
// the resulting snapshot as current.
func (r *Registry) Generate() (*Snapshot, error) {
	snap, err := Generate(r.mainName, r.loader, func(o *Options) { *o = r.options })
	if err != nil {
		return nil, err
	}
	if err := r.Publish(snap); err != nil {
		return nil, err
	}
	return snap, nil
}

// Publish installs snap as the current snapshot and appends it to
// history. It rejects nil so a half-built candidate can never be
// published through the registry.
func (r *Registry) Publish(snap *Snapshot) error {
	if snap == nil {
		return errors.New("audit: refusing to publish nil snapshot")
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.current = snap
	r.published = append(r.published, snap)
	return nil
}

// Current returns the last successfully published snapshot, or nil.
func (r *Registry) Current() *Snapshot {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.current
}

// History returns the published snapshots in publication order.
func (r *Registry) History() []*Snapshot {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]*Snapshot, len(r.published))
	copy(out, r.published)
	return out
}

// Reaudit runs the re-check entry point against the current snapshot.
// On success the fresh Next snapshot is published; on failure the
// current snapshot and history are untouched.
func (r *Registry) Reaudit() (*ReauditReport, error) {
	r.mu.RLock()
	prev := r.current
	r.mu.RUnlock()
	if prev == nil {
		return nil, errors.New("audit: registry has no published snapshot; call Generate or Publish first")
	}
	rep, err := Reaudit(prev, r.loader, func(o *Options) { *o = r.options })
	if err != nil {
		return rep, err
	}
	if rep.Next != nil {
		if perr := r.Publish(rep.Next); perr != nil {
			return rep, perr
		}
	}
	return rep, nil
}
