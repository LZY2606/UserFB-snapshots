// Package core owns the mutable module library: immutable per-version storage,
// atomic commits, atomic multi-instance rebinding and equivalence comparison.
package core

import (
	"sort"
	"sync"

	"boolmod/internal/eval"
	"boolmod/internal/model"
	"boolmod/internal/validate"
)

// Store is the concurrency-safe library of committed module versions.
type Store struct {
	mu       sync.RWMutex
	versions map[string]model.Version // key: fullID "module@version"
	next     map[string]int           // next version number per module ID
}

// NewStore creates an empty library. Version numbers start at 1 per module.
func NewStore() *Store {
	return &Store{versions: map[string]model.Version{}, next: map[string]int{}}
}

func (s *Store) nextVersion(moduleID string) int {
	if v, ok := s.next[moduleID]; ok && v > 0 {
		return v
	}
	return 1
}

// Get implements validate.Store and eval.Store.
func (s *Store) Get(fullID string) (model.Version, bool) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	v, ok := s.versions[fullID]
	return v, ok
}

// ModuleSummary describes one module line in the library.
type ModuleSummary struct {
	ModuleID string `json:"moduleId"`
	Versions []int  `json:"versions"`
}

// List returns all modules sorted by ID with their sorted version numbers.
func (s *Store) List() []ModuleSummary {
	s.mu.RLock()
	defer s.mu.RUnlock()
	byMod := map[string][]int{}
	for full := range s.versions {
		mod, ver, ok := validate.SplitFullID(full)
		if !ok {
			continue
		}
		byMod[mod] = append(byMod[mod], ver)
	}
	out := make([]ModuleSummary, 0, len(byMod))
	for mod, vers := range byMod {
		sort.Ints(vers)
		out = append(out, ModuleSummary{ModuleID: mod, Versions: vers})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].ModuleID < out[j].ModuleID })
	return out
}

// Snapshot returns a deep-enough copy of every committed version.
func (s *Store) Snapshot() map[string]model.Version {
	s.mu.RLock()
	defer s.mu.RUnlock()
	out := make(map[string]model.Version, len(s.versions))
	for k, v := range s.versions {
		out[k] = cloneVersion(v)
	}
	return out
}

// Reset replaces the library contents atomically (used by the demo reset
// button); the receiver keeps its lock, so no mutex is ever copied.
func (s *Store) Reset(vs map[string]model.Version, next map[string]int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.versions = vs
	s.next = next
}

// Internals returns the raw maps so a freshly built store can hand them over.
func (s *Store) Internals() (map[string]model.Version, map[string]int) {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.versions, s.next
}

// LoadAll replaces the whole library (used by import/seed reset).
func (s *Store) LoadAll(vs []model.Version) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	candidate := map[string]model.Version{}
	next := map[string]int{}
	for _, v := range vs {
		if _, _, ok := validate.SplitFullID(v.FullID()); !ok {
			return &validate.Error{Problems: []validate.Problem{{Code: "version.id.invalid", Message: v.FullID()}}}
		}
		if _, dup := candidate[v.FullID()]; dup {
			return &validate.Error{Problems: []validate.Problem{{Code: "version.duplicate", Message: v.FullID()}}}
		}
		candidate[v.FullID()] = v
		if v.Version+1 > next[v.ModuleID] {
			next[v.ModuleID] = v.Version + 1
		}
	}
	if cyc := validate.DependencyCycle(candidate); cyc != nil {
		return &validate.Error{Problems: []validate.Problem{{Code: "dependency.cycle", Message: "模块依赖环: " + joinPath(cyc)}}}
	}
	// structural validation in dependency order
	for _, v := range sortedVersions(candidate) {
		if err := validate.Check(v, lookupMap(candidate)); err != nil {
			return err
		}
	}
	s.versions = candidate
	s.next = next
	return nil
}

// Commit validates draft and stores it as the next immutable version of its
// module. Draft.Version is ignored; the store assigns the number. Instances
// anywhere else keep pointing at older revisions and are untouched.
func (s *Store) Commit(draft model.Version) (model.Version, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if draft.ModuleID == "" {
		return model.Version{}, &validate.Error{Problems: []validate.Problem{{Code: "module.id.empty", Message: "模块 ID 为空"}}}
	}
	draft.Version = s.nextVersion(draft.ModuleID)
	if err := validate.Check(draft, lookupMap(s.versions)); err != nil {
		return model.Version{}, err
	}
	// dependency-cycle check over the whole library including the candidate
	merged := make(map[string]model.Version, len(s.versions)+1)
	for k, v := range s.versions {
		merged[k] = v
	}
	merged[draft.FullID()] = draft
	if cyc := validate.DependencyCycle(merged); cyc != nil {
		return model.Version{}, &validate.Error{Problems: []validate.Problem{{Code: "dependency.cycle", Message: "模块依赖环: " + joinPath(cyc)}}}
	}
	s.versions[draft.FullID()] = cloneVersion(draft)
	s.next[draft.ModuleID] = draft.Version + 1
	return cloneVersion(draft), nil
}

// RebindChange moves one instance node to another concrete module version.
type RebindChange struct {
	NodeID string `json:"nodeId"`
	FullID string `json:"fullId"`
}

// Rebind applies every change to an in-memory candidate and runs ALL interface
// and global wiring checks before anything is stored. On any problem the
// library is untouched and no half-updated version exists. On success a new
// immutable version of the host module is committed; the previous one remains
// for other instances.
func (s *Store) Rebind(moduleID string, version int, changes []RebindChange) (model.Version, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	host, ok := s.versions[model.Version{ModuleID: moduleID, Version: version}.FullID()]
	if !ok {
		return model.Version{}, &validate.Error{Problems: []validate.Problem{{
			Code: "version.missing", Message: "宿主版本不存在: " + moduleID,
		}}}
	}
	candidate := cloneVersion(host)
	nodeIndex := map[string]int{}
	for i, n := range candidate.Nodes {
		nodeIndex[n.ID] = i
	}

	var probs []validate.Problem
	seen := map[string]bool{}
	for _, ch := range changes {
		if seen[ch.NodeID] {
			probs = append(probs, validate.Problem{Code: "rebind.duplicate", Message: "实例重复出现在换版列表: " + ch.NodeID})
			continue
		}
		seen[ch.NodeID] = true
		idx, ok := nodeIndex[ch.NodeID]
		if !ok {
			probs = append(probs, validate.Problem{Code: "rebind.node.missing", Message: "宿主中没有实例: " + ch.NodeID})
			continue
		}
		n := candidate.Nodes[idx]
		if n.Kind != "instance" {
			probs = append(probs, validate.Problem{Code: "rebind.node.kind", Message: "节点不是实例: " + ch.NodeID})
			continue
		}
		target, exists := s.versions[ch.FullID]
		if !exists {
			probs = append(probs, validate.Problem{Code: "rebind.target.missing", Message: "目标版本不存在: " + ch.FullID})
			continue
		}
		old, _ := s.versions[n.ModuleID]
		// explicit interface pre-check: removed ports and direction flips
		for _, op := range old.Ports {
			np, ok := target.PortByID(op.ID)
			if !ok {
				probs = append(probs, validate.Problem{Code: "rebind.port.removed",
					Message: "实例 " + ch.NodeID + " 的新模块删除了端口 " + op.ID})
				continue
			}
			if np.Dir != op.Dir {
				probs = append(probs, validate.Problem{Code: "rebind.port.direction",
					Message: "实例 " + ch.NodeID + " 的端口 " + op.ID + " 方向由 " + string(op.Dir) + " 变为 " + string(np.Dir)})
			}
		}
		n.ModuleID = ch.FullID
		candidate.Nodes[idx] = n
	}
	if len(probs) > 0 {
		return model.Version{}, &validate.Error{Problems: probs}
	}

	// global wiring check on the complete candidate (dangling inputs,
	// multi-drive, invalid endpoints, combinational cycles, ...)
	if err := validate.Check(candidate, lookupMap(s.versions)); err != nil {
		return model.Version{}, err
	}
	merged := make(map[string]model.Version, len(s.versions)+1)
	for k, v := range s.versions {
		merged[k] = v
	}
	candidate.Version = s.nextVersion(moduleID)
	merged[candidate.FullID()] = candidate
	if cyc := validate.DependencyCycle(merged); cyc != nil {
		return model.Version{}, &validate.Error{Problems: []validate.Problem{{Code: "dependency.cycle", Message: "模块依赖环: " + joinPath(cyc)}}}
	}
	s.versions[candidate.FullID()] = candidate
	s.next[moduleID] = candidate.Version + 1
	return cloneVersion(candidate), nil
}

// Compare compiles both root versions and runs the exhaustive equivalence
// check implemented in the eval package (no external solver).
func (s *Store) Compare(oldFull, newFull string) (eval.CompareReport, error) {
	s.mu.RLock()
	snap := make(map[string]model.Version, len(s.versions))
	for k, v := range s.versions {
		snap[k] = v
	}
	oldV, ok1 := snap[oldFull]
	newV, ok2 := snap[newFull]
	s.mu.RUnlock()
	var rep eval.CompareReport
	if !ok1 || !ok2 {
		return rep, &validate.Error{Problems: []validate.Problem{{Code: "version.missing", Message: "待比较版本不存在"}}}
	}
	comp := eval.NewCompiler(lookupMap(snap))
	oldC, err := comp.Compile(oldV)
	if err != nil {
		return rep, err
	}
	newC, err := comp.Compile(newV)
	if err != nil {
		return rep, err
	}
	return eval.Compare(oldC, newC, oldV, newV), nil
}

// Eval evaluates one committed version for a given input assignment.
func (s *Store) Eval(fullID string, input map[string]bool) (map[string]bool, []*eval.Frame, error) {
	s.mu.RLock()
	snap := make(map[string]model.Version, len(s.versions))
	for k, v := range s.versions {
		snap[k] = v
	}
	v, ok := snap[fullID]
	s.mu.RUnlock()
	if !ok {
		return nil, nil, &validate.Error{Problems: []validate.Problem{{Code: "version.missing", Message: fullID}}}
	}
	comp := eval.NewCompiler(lookupMap(snap))
	c, err := comp.Compile(v)
	if err != nil {
		return nil, nil, err
	}
	return c.Eval(input)
}

func cloneVersion(v model.Version) model.Version {
	cp := v
	cp.Ports = append([]model.Port(nil), v.Ports...)
	cp.Nodes = append([]model.Node(nil), v.Nodes...)
	cp.Wires = append([]model.Wire(nil), v.Wires...)
	return cp
}

func joinPath(p []string) string {
	out := ""
	for i, x := range p {
		if i > 0 {
			out += " -> "
		}
		out += x
	}
	return out
}

type lookupMap map[string]model.Version

func (m lookupMap) Get(fullID string) (model.Version, bool) { v, ok := m[fullID]; return v, ok }

func sortedVersions(all map[string]model.Version) []model.Version {
	out := make([]model.Version, 0, len(all))
	for _, v := range all {
		out = append(out, v)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].FullID() < out[j].FullID() })
	return out
}
