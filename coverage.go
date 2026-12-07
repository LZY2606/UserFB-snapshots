/*
Copyright 2014 Google Inc. All rights reserved.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

package fuzz

import (
	"fmt"
	"math/rand"
	"reflect"
	"sort"
	"strings"
)

// CoverageKind classifies the boundary value an Obligation asks for.
type CoverageKind int

const (
	// CoverageIntRange requires an integer field to take each of the
	// obligation's Min, midpoint and Max values at least once.
	CoverageIntRange CoverageKind = iota
	// CoveragePointerNil requires a pointer field to be nil at least once.
	CoveragePointerNil
	// CoveragePointerNotNil requires a pointer field to be non-nil at least
	// once.
	CoveragePointerNotNil
	// CoverageCollectionNil requires a slice or map field to be nil at least
	// once.
	CoverageCollectionNil
	// CoverageCollectionEmpty requires a slice or map field to be non-nil but
	// empty at least once.
	CoverageCollectionEmpty
	// CoverageCollectionLenOne requires a slice or map field to hold exactly
	// one element at least once.
	CoverageCollectionLenOne
)

// String returns a stable, human-readable name for the kind.
func (k CoverageKind) String() string {
	switch k {
	case CoverageIntRange:
		return "int range"
	case CoveragePointerNil:
		return "pointer nil"
	case CoveragePointerNotNil:
		return "pointer not nil"
	case CoverageCollectionNil:
		return "collection nil"
	case CoverageCollectionEmpty:
		return "collection empty"
	case CoverageCollectionLenOne:
		return "collection len one"
	default:
		return fmt.Sprintf("unknown kind %d", int(k))
	}
}

// Obligation is one entry of a boundary coverage plan.
//
// Path locates a field using Go field names, joined with ".". Every element
// of a slice or array is written as "*", so one obligation covers every
// element position; repeated elements still count as the same obligation.
// Map values are written as "{}" because map keys are not addressable and
// never appear in a path. The empty path addresses the Fuzz target itself.
//
// Min and Max define the closed integer interval for CoverageIntRange
// (whose midpoint is Min + (Max-Min)/2) and are ignored for every other
// kind.
type Obligation struct {
	Path     string
	Kind     CoverageKind
	Min, Max int64
}

// ObligationStatus is the verdict for a single obligation once the budget is
// spent.
type ObligationStatus int

const (
	// StatusSatisfied means every boundary value was seen.
	StatusSatisfied ObligationStatus = iota
	// StatusReachedNotMet means the path was visited, but at least one
	// required value was never observed.
	StatusReachedNotMet
	// StatusNeverReached means no fuzzed object ever contained the path, for
	// example because a parent pointer stayed nil or the field does not
	// exist.
	StatusNeverReached
)

// String returns a stable, human-readable name for the status.
func (s ObligationStatus) String() string {
	switch s {
	case StatusSatisfied:
		return "SATISFIED"
	case StatusReachedNotMet:
		return "REACHED BUT TARGET VALUE NOT SEEN"
	case StatusNeverReached:
		return "NEVER REACHED"
	default:
		return fmt.Sprintf("unknown status %d", int(s))
	}
}

// ObligationResult is the per-obligation entry of a CoverageReport.
type ObligationResult struct {
	Obligation Obligation
	Status     ObligationStatus
	// Missing lists the boundary values that were not seen, e.g.
	// "mid=15" for an int range or "pointer not nil" for a pointer.
	Missing []string
	// Note is set when an obligation does not match the kind found at its
	// path, e.g. an int range declared on a string field.
	Note string
}

// CoverageReport is a reviewable snapshot of a coverage run.
type CoverageReport struct {
	// Seed is the seed the Fuzzer was created with, or -1 if the random
	// source was replaced via RandSource and its seed is unknown.
	Seed int64
	// Budget is the number of Fuzz calls the plan was allowed to record.
	Budget int
	// Rounds is the number of Fuzz calls observed so far.
	Rounds int
	// Draws is the total number of random draws consumed. It is -1 if the
	// random source was replaced after coverage was enabled.
	Draws int64
	// Results holds one entry per declared obligation, sorted by path and
	// kind. Repeated slice elements sharing a path still produce one entry.
	Results []ObligationResult
	// Satisfied is true iff every obligation is StatusSatisfied.
	Satisfied bool
}

// String renders the plan, the fixed seed and the per-obligation verdicts so
// a run can be audited from the test log.
func (r CoverageReport) String() string {
	var b strings.Builder
	fmt.Fprintf(&b, "coverage plan (seed=%d, budget=%d, rounds=%d, draws=%d, satisfied=%t):\n",
		r.Seed, r.Budget, r.Rounds, r.Draws, r.Satisfied)
	for _, res := range r.Results {
		path := res.Obligation.Path
		if path == "" {
			path = "<root>"
		}
		fmt.Fprintf(&b, "  %-32s %s", res.Status, path)
		if res.Obligation.Kind == CoverageIntRange {
			fmt.Fprintf(&b, " %s[%d..%d]", res.Obligation.Kind, res.Obligation.Min, res.Obligation.Max)
		} else {
			fmt.Fprintf(&b, " %s", res.Obligation.Kind)
		}
		if len(res.Missing) > 0 {
			fmt.Fprintf(&b, " missing=%s", strings.Join(res.Missing, ","))
		}
		if res.Note != "" {
			fmt.Fprintf(&b, " note=%q", res.Note)
		}
		b.WriteByte('\n')
	}
	return b.String()
}

// obligationKey identifies an obligation independently of the elements that
// repeat its path.
type obligationKey struct {
	path string
	kind CoverageKind
}

// intTarget is one still-to-see boundary value of an int range.
type intTarget struct {
	label string
	value int64
	hit   bool
}

// obligationState is the mutable bookkeeping for one obligation. Its size is
// fixed: nothing per round or per fuzzed object is ever stored.
type obligationState struct {
	obl     Obligation
	reached bool
	// hit is used by the single-condition pointer/collection kinds.
	hit bool
	// targets is used by CoverageIntRange.
	targets []intTarget
	note    string
}

func (st *obligationState) satisfied() bool {
	if st.obl.Kind == CoverageIntRange {
		for i := range st.targets {
			if !st.targets[i].hit {
				return false
			}
		}
		return true
	}
	return st.hit
}

func (st *obligationState) missing() []string {
	if st.obl.Kind == CoverageIntRange {
		var out []string
		for i := range st.targets {
			if !st.targets[i].hit {
				out = append(out, st.targets[i].label)
			}
		}
		return out
	}
	if st.hit {
		return nil
	}
	return []string{st.obl.Kind.String()}
}

// trieNode mirrors the field paths of the plan. A node holds the obligations
// declared on its path and one child per path segment (field name, "*" or
// "{}").
type trieNode struct {
	children map[string]*trieNode
	states   []*obligationState
}

func newTrieNode() *trieNode {
	return &trieNode{children: map[string]*trieNode{}}
}

func (n *trieNode) child(segment string) *trieNode {
	ch := n.children[segment]
	if ch == nil {
		ch = newTrieNode()
		n.children[segment] = ch
	}
	return ch
}

func (n *trieNode) find(segments []string) *trieNode {
	cur := n
	for _, seg := range segments {
		ch := cur.children[seg]
		if ch == nil {
			return nil
		}
		cur = ch
	}
	return cur
}

// CoveragePlan steers a Fuzzer toward a fixed set of boundary values and
// records which ones the fuzzed objects actually carried.
type CoveragePlan struct {
	fuzzer *Fuzzer
	seed   int64
	budget int
	rounds int
	trie   *trieNode
	states map[obligationKey]*obligationState
	order  []obligationKey
}

// EnableCoverage turns on explicit boundary coverage for f. The fuzzer is
// steered so that every reachable obligation is filled with its boundary
// values instead of waiting for those values to occur randomly. At most
// budget Fuzz calls are recorded; later calls still fuzz normally but no
// longer change the verdict.
//
// Enabling coverage never changes the random draw sequence of a fuzzer with
// coverage disabled: see DisableCoverage.
func (f *Fuzzer) EnableCoverage(obligations []Obligation, budget int) *CoveragePlan {
	if budget < 0 {
		panic("coverage budget must be >= 0")
	}
	p := &CoveragePlan{
		fuzzer: f,
		seed:   f.initialSeed,
		budget: budget,
		trie:   newTrieNode(),
		states: map[obligationKey]*obligationState{},
	}
	for _, obl := range obligations {
		validateObligation(obl)
		key := obligationKey{path: obl.Path, kind: obl.Kind}
		if _, dup := p.states[key]; dup {
			panic(fmt.Sprintf("duplicate coverage obligation: path=%q kind=%s", obl.Path, obl.Kind))
		}
		st := &obligationState{obl: obl}
		if obl.Kind == CoverageIntRange {
			mid := obl.Min + (obl.Max-obl.Min)/2
			st.targets = []intTarget{
				{label: fmt.Sprintf("min=%d", obl.Min), value: obl.Min},
				{label: fmt.Sprintf("mid=%d", mid), value: mid},
				{label: fmt.Sprintf("max=%d", obl.Max), value: obl.Max},
			}
		}
		p.states[key] = st
		p.order = append(p.order, key)

		// File the state under its path, creating intermediate nodes.
		node := p.trie
		if obl.Path != "" {
			for _, seg := range strings.Split(obl.Path, ".") {
				node = node.child(seg)
			}
		}
		node.states = append(node.states, st)
	}
	// Count random draws without altering their order, so the report can be
	// audited against a fixed seed.
	if _, ok := f.source.(*coverageSource); !ok {
		f.source = &coverageSource{src: f.source}
		f.r = rand.New(f.source)
	}
	f.coverage = p
	return p
}

// DisableCoverage turns boundary coverage off. The random source keeps
// delegating every draw one-to-one, so the sequence produced from the same
// seed is exactly the one an ordinary fuzzer would produce.
func (f *Fuzzer) DisableCoverage() {
	f.coverage = nil
}

func validateObligation(obl Obligation) {
	if obl.Kind < CoverageIntRange || obl.Kind > CoverageCollectionLenOne {
		panic(fmt.Sprintf("unknown coverage kind %d", obl.Kind))
	}
	if obl.Path != "" {
		for _, seg := range strings.Split(obl.Path, ".") {
			if seg == "*" || seg == "{}" {
				continue
			}
			if !isFieldSegment(seg) {
				panic(fmt.Sprintf("invalid field path %q: %q is not a field name, * or {}", obl.Path, seg))
			}
		}
	}
	if obl.Kind == CoverageIntRange && obl.Min > obl.Max {
		panic(fmt.Sprintf("int range obligation on %q has Min %d > Max %d", obl.Path, obl.Min, obl.Max))
	}
}

func isFieldSegment(s string) bool {
	for i, r := range s {
		switch {
		case r == '_':
			if i == 0 {
				return false
			}
		case r >= '0' && r <= '9':
			if i == 0 {
				return false
			}
		case (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z'):
		default:
			return false
		}
	}
	return true
}

// beginRound accounts one top-level Fuzz call.
func (p *CoveragePlan) beginRound() {
	p.rounds++
}

// live reports whether the current round still falls inside the budget.
func (p *CoveragePlan) live() bool {
	return p.rounds <= p.budget
}

func (p *CoveragePlan) draws() int64 {
	if cs, ok := p.fuzzer.source.(*coverageSource); ok {
		return cs.draws
	}
	return -1
}

// Satisfied reports whether every obligation has seen all its boundary
// values.
func (p *CoveragePlan) Satisfied() bool {
	for _, st := range p.states {
		if !st.satisfied() {
			return false
		}
	}
	return true
}

// Report builds the reviewable verdict for the run so far.
func (p *CoveragePlan) Report() CoverageReport {
	keys := append([]obligationKey(nil), p.order...)
	sort.SliceStable(keys, func(i, j int) bool {
		if keys[i].path != keys[j].path {
			return keys[i].path < keys[j].path
		}
		return keys[i].kind < keys[j].kind
	})
	results := make([]ObligationResult, 0, len(keys))
	allSatisfied := true
	for _, key := range keys {
		st := p.states[key]
		res := ObligationResult{Obligation: st.obl, Note: st.note}
		switch {
		case st.satisfied():
			res.Status = StatusSatisfied
		case !st.reached:
			res.Status = StatusNeverReached
			allSatisfied = false
		default:
			res.Status = StatusReachedNotMet
			allSatisfied = false
			res.Missing = st.missing()
		}
		results = append(results, res)
	}
	return CoverageReport{
		Seed:      p.seed,
		Budget:    p.budget,
		Rounds:    p.rounds,
		Draws:     p.draws(),
		Results:   results,
		Satisfied: allSatisfied,
	}
}

// coverageSource delegates every draw to the original source while counting
// them. It implements both rand.Source and rand.Source64 and never inserts or
// reorders draws, so wrapping a source leaves the generated sequence
// untouched.
type coverageSource struct {
	src   rand.Source
	draws int64
}

func (s *coverageSource) Int63() int64 {
	s.draws++
	return s.src.Int63()
}

func (s *coverageSource) Uint64() uint64 {
	s.draws++
	if s64, ok := s.src.(rand.Source64); ok {
		return s64.Uint64()
	}
	return uint64(s.src.Int63()) >> 1
}

func (s *coverageSource) Seed(seed int64) {
	s.draws = 0
	s.src.Seed(seed)
}

// --- fuzzerContext path tracking ----------------------------------------------

// enter pushes a path segment. It returns false (and pushes nothing) when
// coverage is disabled, so the disabled fuzzer keeps zero bookkeeping.
func (fc *fuzzerContext) enter(segment string) bool {
	if fc.fuzzer.coverage == nil {
		return false
	}
	fc.path = append(fc.path, segment)
	return true
}

func (fc *fuzzerContext) leave(active bool) {
	if active {
		fc.path = fc.path[:len(fc.path)-1]
	}
}

func (fc *fuzzerContext) fuzzField(v reflect.Value, name string) {
	active := fc.enter(name)
	fc.doFuzz(v, 0)
	fc.leave(active)
}

func (fc *fuzzerContext) fuzzElement(v reflect.Value) {
	active := fc.enter("*")
	fc.doFuzz(v, 0)
	fc.leave(active)
}

func (fc *fuzzerContext) fuzzMapValue(v reflect.Value) {
	active := fc.enter("{}")
	fc.doFuzz(v, 0)
	fc.leave(active)
}

// planNode returns the trie node for the current path, or nil when the path
// carries no obligation. Steering is suspended outside the budget and inside
// a subtree a custom generator replaced.
func (fc *fuzzerContext) planNode() *trieNode {
	p := fc.fuzzer.coverage
	if p == nil || fc.pathOff || !p.live() {
		return nil
	}
	return p.trie.find(fc.path)
}

// coverageFill places a still-missing int boundary value when an int-range
// obligation governs the current path. It returns true when it set v itself.
func (fc *fuzzerContext) coverageFill(v reflect.Value) bool {
	node := fc.planNode()
	if node == nil || !isIntegerKind(v.Kind()) {
		return false
	}
	for _, st := range node.states {
		if st.obl.Kind != CoverageIntRange {
			continue
		}
		for i := range st.targets {
			if !st.targets[i].hit {
				setInteger(v, st.targets[i].value)
				return true
			}
		}
	}
	return false
}

// ptrDecision chooses whether the pointer at the current path is allocated,
// forcing the still-missing nil/non-nil boundary before falling back to the
// ordinary NilChance draw.
func (fc *fuzzerContext) ptrDecision() bool {
	node := fc.planNode()
	if node == nil {
		return fc.fuzzer.genShouldFill()
	}
	var wantNil, wantSet bool
	for _, st := range node.states {
		switch st.obl.Kind {
		case CoveragePointerNil:
			if !st.hit {
				wantNil = true
			}
		case CoveragePointerNotNil:
			if !st.hit {
				wantSet = true
			}
		}
	}
	switch {
	case wantNil:
		return false
	case wantSet:
		return true
	default:
		return fc.fuzzer.genShouldFill()
	}
}

// collectionDecision chooses the shape of the slice/map at the current path,
// forcing still-missing nil/empty/len-one boundaries in that order before
// falling back to ordinary random generation.
func (fc *fuzzerContext) collectionDecision() (nonNil bool, n int) {
	node := fc.planNode()
	if node == nil {
		if fc.fuzzer.genShouldFill() {
			return true, fc.fuzzer.genElementCount()
		}
		return false, 0
	}
	var wantNil, wantEmpty, wantOne bool
	for _, st := range node.states {
		switch st.obl.Kind {
		case CoverageCollectionNil:
			if !st.hit {
				wantNil = true
			}
		case CoverageCollectionEmpty:
			if !st.hit {
				wantEmpty = true
			}
		case CoverageCollectionLenOne:
			if !st.hit {
				wantOne = true
			}
		}
	}
	switch {
	case wantNil:
		return false, 0
	case wantEmpty:
		return true, 0
	case wantOne:
		return true, 1
	}
	if fc.fuzzer.genShouldFill() {
		return true, fc.fuzzer.genElementCount()
	}
	return false, 0
}

// --- accounting over the final fuzzed object ----------------------------------

// observeRoot walks the object the property test actually received and
// accounts every obligation from the values found there. Nothing is stored
// per round: the walk only flips fixed-size state. Its stack is bounded by
// the reflection depth, itself capped by Fuzzer.MaxDepth.
func (p *CoveragePlan) observeRoot(root reflect.Value) {
	if !p.live() {
		return
	}
	p.walk(p.trie, root)
}

func (p *CoveragePlan) walk(node *trieNode, v reflect.Value) {
	for _, st := range node.states {
		st.reached = true
		p.account(st, v)
	}
	if len(node.children) == 0 {
		return
	}
	// Pointers and interfaces add no path segment: unwrap in place (once,
	// so the node's states are not re-evaluated against the dereferenced
	// value) and stop when a nil parent makes every child unreachable.
	for v.Kind() == reflect.Ptr || v.Kind() == reflect.Interface {
		if v.IsNil() {
			return
		}
		v = v.Elem()
	}
	switch v.Kind() {
	case reflect.Struct:
		for name, ch := range node.children {
			if name == "*" || name == "{}" {
				continue
			}
			if f := v.FieldByName(name); f.IsValid() {
				p.walk(ch, f)
			}
		}
	case reflect.Slice, reflect.Array:
		ch := node.children["*"]
		if ch == nil {
			return
		}
		for i := 0; i < v.Len(); i++ {
			p.walk(ch, v.Index(i))
		}
	case reflect.Map:
		ch := node.children["{}"]
		if ch == nil {
			return
		}
		iter := v.MapRange()
		for iter.Next() {
			p.walk(ch, iter.Value())
		}
	}
}

// account credits one obligation with the value v finally holds.
func (p *CoveragePlan) account(st *obligationState, v reflect.Value) {
	switch st.obl.Kind {
	case CoverageIntRange:
		if !isIntegerKind(v.Kind()) {
			if st.note == "" {
				st.note = "integer obligation declared on " + v.Kind().String()
			}
			return
		}
		if isSignedKind(v.Kind()) {
			x := v.Int()
			for i := range st.targets {
				if st.targets[i].value == x {
					st.targets[i].hit = true
				}
			}
			return
		}
		x := v.Uint()
		for i := range st.targets {
			if uint64(st.targets[i].value) == x {
				st.targets[i].hit = true
			}
		}
	case CoveragePointerNil, CoveragePointerNotNil:
		if v.Kind() != reflect.Ptr {
			if st.note == "" {
				st.note = "pointer obligation declared on " + v.Kind().String()
			}
			return
		}
		isNil := v.IsNil()
		if st.obl.Kind == CoveragePointerNil && isNil {
			st.hit = true
		}
		if st.obl.Kind == CoveragePointerNotNil && !isNil {
			st.hit = true
		}
	case CoverageCollectionNil, CoverageCollectionEmpty, CoverageCollectionLenOne:
		if v.Kind() != reflect.Slice && v.Kind() != reflect.Map {
			if st.note == "" {
				st.note = "collection obligation declared on " + v.Kind().String()
			}
			return
		}
		isNil := v.IsNil()
		n := v.Len()
		switch st.obl.Kind {
		case CoverageCollectionNil:
			if isNil {
				st.hit = true
			}
		case CoverageCollectionEmpty:
			if !isNil && n == 0 {
				st.hit = true
			}
		case CoverageCollectionLenOne:
			if !isNil && n == 1 {
				st.hit = true
			}
		}
	}
}

func setInteger(v reflect.Value, target int64) {
	if isSignedKind(v.Kind()) {
		v.SetInt(target)
		return
	}
	v.SetUint(uint64(target))
}

func isSignedKind(k reflect.Kind) bool {
	switch k {
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64:
		return true
	}
	return false
}

func isIntegerKind(k reflect.Kind) bool {
	switch k {
	case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64,
		reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64,
		reflect.Uintptr:
		return true
	}
	return false
}
