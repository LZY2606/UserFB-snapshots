package stateless

import (
	"context"
	"fmt"
	"sort"
)

type candidateKind int

const (
	candidateIgnored candidateKind = iota
	candidateTransition
	candidateInternal
)

type parallelCandidate struct {
	leaf      *stateRepresentation // active leaf that found the handler
	region    int                  // region declaration index
	declaring *stateRepresentation // state that declared the handler
	source    *stateRepresentation // active leaf, or the shared ancestor for cross-region handlers
	handler   triggerBehaviour
	kind      candidateKind
	shared    bool
	dest      *stateRepresentation

	// exitSet contains the states that would run exit actions for this
	// candidate, starting at its source leaf and stopping below the lowest
	// common ancestor with dest.
	exitSet map[*stateRepresentation]struct{}

	// expansion holds the active leaves produced by entering dest.
	expansion  []*stateRepresentation
	transition Transition
}

type guardOutcome struct {
	met   bool
	unmet []string
}

type parallelPlan struct {
	retained []*parallelCandidate

	newLeaves   []*stateRepresentation
	exitStates  []*stateRepresentation
	entryStates []*stateRepresentation
	entryTrans  map[*stateRepresentation]Transition
}

func (sm *StateMachine) hasParallel() bool {
	return sm.parallelRoots != nil
}

// shouldUseParallelPath decides whether a trigger must go through the
// orthogonal scheduler. An active leaf forest always qualifies, as does a
// machine sitting in a parallel composite. Before the forest has been
// committed, the trigger only qualifies when at least one structurally
// configured destination reachable from the current state is a parallel
// composite (i.e. the trigger that enters parallel mode). This keeps ordinary
// transitions in a parallel-enabled machine on the classic code path.
func (sm *StateMachine) shouldUseParallelPath(ctx context.Context, trigger Trigger) bool {
	leaves := sm.activeRepresentations()
	if len(leaves) > 1 {
		return true
	}
	state, _, err := sm.stateAccessor(ctx)
	if err != nil {
		return true
	}
	// A single committed leaf means the machine is outside (or about to
	// leave) the composite. Only a parallel composite or a trigger that
	// structurally enters one needs the scheduler; everything else keeps the
	// classic single-state semantics (reentry, dynamic destinations, ...).
	if len(leaves) == 1 {
		leaf := leaves[0]
		return leaf.IsParallel() || sm.triggerEntersParallel(leaf, trigger)
	}
	leaf := sm.representationFor(state)
	if leaf.IsParallel() {
		return true
	}
	return sm.triggerEntersParallel(leaf, trigger)
}

// triggerEntersParallel reports whether any handler reachable from leaf for
// trigger statically targets a parallel composite.
func (sm *StateMachine) triggerEntersParallel(leaf *stateRepresentation, trigger Trigger) bool {
	for cur := leaf; cur != nil; cur = cur.Superstate {
		for _, b := range cur.TriggerBehaviours[trigger] {
			if t, ok := b.(*transitioningTriggerBehaviour); ok && sm.representationFor(t.Destination).IsParallel() {
				return true
			}
		}
	}
	return false
}

// syncActiveFromStorage refreshes a committed leaf forest after a classic
// single-state transition, so ActiveStates and State stay consistent with
// external observations.
func (sm *StateMachine) syncActiveFromStorage(ctx context.Context) {
	if len(sm.activeRepresentations()) == 0 {
		return
	}
	state, _, err := sm.stateAccessor(ctx)
	if err != nil {
		return
	}
	rep := sm.representationFor(state)
	sm.stateMutex.Lock()
	sm.activeLeaves = []*stateRepresentation{rep}
	sm.stateMutex.Unlock()
}

func (sm *StateMachine) activeRepresentations() []*stateRepresentation {
	sm.stateMutex.RLock()
	defer sm.stateMutex.RUnlock()
	return append([]*stateRepresentation(nil), sm.activeLeaves...)
}

func (sm *StateMachine) commitActiveLeaves(leaves []*stateRepresentation, ctx context.Context, args ...any) error {
	sm.stateMutex.Lock()
	sm.activeLeaves = append([]*stateRepresentation(nil), leaves...)
	sm.stateMutex.Unlock()
	return sm.setState(ctx, lcaState(leaves), args...)
}

func lcaState(leaves []*stateRepresentation) State {
	if len(leaves) == 0 {
		return nil
	}
	common := leaves[0]
	for _, leaf := range leaves[1:] {
		common = lcaRep(common, leaf)
	}
	if common == nil {
		return leaves[0].State
	}
	return common.State
}

func lcaRep(a, b *stateRepresentation) *stateRepresentation {
	ancestors := make(map[*stateRepresentation]struct{})
	for cur := a; cur != nil; cur = cur.Superstate {
		ancestors[cur] = struct{}{}
	}
	for cur := b; cur != nil; cur = cur.Superstate {
		if _, ok := ancestors[cur]; ok {
			return cur
		}
	}
	return nil
}

func isAncestorOrSelf(ancestor, state *stateRepresentation) bool {
	return ancestor.IncludeState(state.State)
}

func (sm *StateMachine) representationFor(state State) *stateRepresentation {
	sr := sm.stateRepresentation(state)
	sm.registerParallelRoot(sr)
	return sr
}

// activeLeavesOrCurrent returns the explicit forest when a parallel machine
// has committed one, otherwise the single state read from storage.
func (sm *StateMachine) activeLeavesOrCurrent(ctx context.Context) ([]*stateRepresentation, error) {
	if leaves := sm.activeRepresentations(); len(leaves) != 0 {
		return leaves, nil
	}
	state, _, err := sm.stateAccessor(ctx)
	if err != nil {
		return nil, err
	}
	rep := sm.representationFor(state)
	if rep.IsParallel() {
		return sm.expandDestination(rep), nil
	}
	return []*stateRepresentation{rep}, nil
}

// descendInitial follows the initial transition chain of rep and returns the
// active leaf it descends to. Every target must be a direct substate, which
// mirrors the validation performed by the classic enterState path.
func (sm *StateMachine) descendInitial(rep *stateRepresentation) *stateRepresentation {
	cur := rep
	seen := map[*stateRepresentation]struct{}{}
	for cur.HasInitialState {
		if _, ok := seen[cur]; ok {
			panic(fmt.Sprintf("stateless: Initial transition cycle detected at state '%v'.", cur.State))
		}
		seen[cur] = struct{}{}
		target := sm.representationFor(cur.InitialTransitionTarget)
		valid := false
		for _, sub := range cur.Substates {
			if sub.State == target.State {
				valid = true
				break
			}
		}
		if !valid {
			panic(fmt.Sprintf("stateless: The target (%v) for the initial transition is not a substate.", cur.InitialTransitionTarget))
		}
		cur = target
	}
	return cur
}

// expandDestination validates dest and returns the one leaf per parallel
// region, or the single initial-descended leaf for an ordinary state.
// Structurally invalid parallel composites panic here, before any action runs.
func (sm *StateMachine) expandDestination(dest *stateRepresentation) []*stateRepresentation {
	if dest.IsParallel() {
		sm.validateParallelStructure(dest)
		leaves := make([]*stateRepresentation, len(dest.RegionRoots))
		for i, root := range dest.RegionRoots {
			leaves[i] = sm.descendInitial(root)
		}
		return leaves
	}
	return []*stateRepresentation{sm.descendInitial(dest)}
}

func (sm *StateMachine) evaluateGuard(ctx context.Context, b triggerBehaviour, cache map[triggerBehaviour]guardOutcome, args ...any) guardOutcome {
	if out, ok := cache[b]; ok {
		return out
	}
	var out guardOutcome
	unmet := b.UnmetGuardConditions(ctx, nil, args...)
	if len(unmet) == 0 {
		out.met = true
	} else {
		out.unmet = append([]string(nil), unmet...)
	}
	cache[b] = out
	return out
}

func (sm *StateMachine) findHandlerInState(ctx context.Context, sr *stateRepresentation, trigger Trigger, cache map[triggerBehaviour]guardOutcome, args ...any) (triggerBehaviourResult, bool) {
	possible, ok := sr.TriggerBehaviours[trigger]
	if !ok {
		return triggerBehaviourResult{}, false
	}
	var result triggerBehaviourResult
	for _, b := range possible {
		out := sm.evaluateGuard(ctx, b, cache, args...)
		if out.met {
			if result.Handler != nil && len(result.UnmetGuardConditions) == 0 {
				panic(fmt.Sprintf("stateless: Multiple permitted exit transitions are configured from state '%v' for trigger '%v'. Guard clauses must be mutually exclusive.", sr.State, trigger))
			}
			result.Handler = b
			result.UnmetGuardConditions = nil
		} else if result.Handler == nil {
			result.Handler = b
			result.UnmetGuardConditions = append([]string(nil), out.unmet...)
		}
	}
	return result, result.Handler != nil && len(result.UnmetGuardConditions) == 0
}

// findHandlerInnermost walks the leaf-to-root chain and returns the first
// handler whose guards are met along with the state that declared it.
func (sm *StateMachine) findHandlerInnermost(ctx context.Context, leaf *stateRepresentation, trigger Trigger, cache map[triggerBehaviour]guardOutcome, args ...any) (triggerBehaviourResult, *stateRepresentation, bool) {
	var fallback triggerBehaviourResult
	var fallbackDecl *stateRepresentation
	for cur := leaf; cur != nil; cur = cur.Superstate {
		result, ok := sm.findHandlerInState(ctx, cur, trigger, cache, args...)
		if ok {
			return result, cur, true
		}
		if result.Handler != nil && fallback.Handler == nil {
			fallback = result
			fallbackDecl = cur
		}
	}
	return fallback, fallbackDecl, false
}

// regionOf returns the region index containing rep. It reports false when rep
// is a shared ancestor (the parallel composite itself or one of its
// ancestors).
func regionOf(rep *stateRepresentation, leaves []*stateRepresentation, composite *stateRepresentation) (int, bool) {
	if composite != nil && isAncestorOrSelf(rep, composite) {
		return 0, false
	}
	for i, leaf := range leaves {
		if isAncestorOrSelf(rep, leaf) {
			return i, true
		}
	}
	return 0, false
}

func (sm *StateMachine) collectCandidates(ctx context.Context, trigger Trigger, args ...any) ([]*parallelCandidate, triggerBehaviourResult, []*stateRepresentation, error) {
	leaves, err := sm.activeLeavesOrCurrent(ctx)
	if err != nil {
		return nil, triggerBehaviourResult{}, nil, err
	}
	composite := lcaRepOf(leaves)
	cache := make(map[triggerBehaviour]guardOutcome)
	var candidates []*parallelCandidate
	byHandler := make(map[triggerBehaviour]int)
	var unmet triggerBehaviourResult
	hasUnmet := false

	for i, leaf := range leaves {
		result, declaring, ok := sm.findHandlerInnermost(ctx, leaf, trigger, cache, args...)
		if !ok {
			if result.Handler != nil && !hasUnmet {
				unmet = result
				hasUnmet = true
			}
			continue
		}
		if idx, exists := byHandler[result.Handler]; exists {
			c := candidates[idx]
			if repRegion, regional := regionOf(declaring, leaves, composite); !regional {
				c.shared = true
				c.source = declaring
				c.declaring = declaring
			} else if i < repRegion {
				c.region = i
			}
			continue
		}
		idx := -1
		regional := false
		if declaring != nil && declaring != composite {
			if r, ok := regionOf(declaring, leaves, composite); ok {
				idx = r
				regional = true
			}
		}
		c := &parallelCandidate{
			leaf:      leaf,
			region:    idx,
			declaring: declaring,
			source:    leaf,
			handler:   result.Handler,
			transition: Transition{
				Source:  leaf.State,
				Trigger: trigger,
			},
		}
		if regional {
			c.region = idx
			c.source = leaf
		} else {
			c.shared = true
			c.source = declaring
		}
		switch h := result.Handler.(type) {
		case *ignoredTriggerBehaviour:
			c.kind = candidateIgnored
		case *internalTriggerBehaviour:
			c.kind = candidateInternal
			c.transition.Destination = c.source.State
		case *transitioningTriggerBehaviour:
			if c.source.State == h.Destination {
				c.kind = candidateIgnored
				break
			}
			c.kind = candidateTransition
			c.dest = sm.representationFor(h.Destination)
		case *reentryTriggerBehaviour:
			panic(fmt.Sprintf("stateless: Parallel state '%v' does not support reentry transitions for trigger '%v'.", c.source.State, trigger))
		case *dynamicTriggerBehaviour:
			panic(fmt.Sprintf("stateless: Parallel state '%v' does not support dynamic destinations for trigger '%v'.", c.source.State, trigger))
		default:
			panic(fmt.Sprintf("stateless: Unsupported trigger behaviour %T in a parallel state.", result.Handler))
		}
		c.transition.Source = c.source.State
		if c.dest != nil {
			c.transition.Destination = c.dest.State
		}
		byHandler[result.Handler] = len(candidates)
		candidates = append(candidates, c)
	}
	if len(candidates) == 0 {
		if hasUnmet {
			return nil, unmet, leaves, nil
		}
		return nil, triggerBehaviourResult{}, leaves, nil
	}
	return candidates, triggerBehaviourResult{}, leaves, nil
}

func lcaRepOf(leaves []*stateRepresentation) *stateRepresentation {
	if len(leaves) == 0 {
		return nil
	}
	common := leaves[0]
	for _, leaf := range leaves[1:] {
		common = lcaRep(common, leaf)
	}
	return common
}

// parallelComposite returns the innermost parallel composite that contains
// all of the supplied active leaves. It reports nil when the machine runs an
// ordinary, non-parallel configuration.
func (sm *StateMachine) parallelComposite(leaves []*stateRepresentation) *stateRepresentation {
	common := lcaRepOf(leaves)
	if common == nil || !common.IsParallel() {
		return nil
	}
	return common
}

// sameRegionAs reports whether c stays inside one region of composite (or
// inside a non-parallel configuration when composite is nil).
func sameRegionAs(c *parallelCandidate, composite *stateRepresentation, leaves []*stateRepresentation) bool {
	if composite == nil || c.dest == nil {
		return false
	}
	if c.dest == composite {
		return false
	}
	// Locate the region containing the candidate source. The destination must
	// remain within that same region; otherwise the whole parallel
	// configuration is being replaced.
	idx, ok := regionOf(c.source, leaves, composite)
	if !ok || idx < 0 || idx >= len(composite.RegionRoots) {
		return false
	}
	root := composite.RegionRoots[idx]
	return isAncestorOrSelf(root, c.dest)
}

// computeExitSet fills c.exitSet. When the destination leaves the parallel
// composite, leaving it exits every active region, so all active leaves are
// walked. Otherwise only leaves inside the candidate source subtree are
// affected; each is walked up to its lowest common ancestor with the
// destination, exclusive.
func computeExitSet(c *parallelCandidate, leaves []*stateRepresentation, composite *stateRepresentation) {
	c.exitSet = make(map[*stateRepresentation]struct{})
	if c.kind != candidateTransition || c.dest == nil {
		return
	}
	leavesEverything := composite != nil && !isInside(c.dest, composite)
	for _, leaf := range leaves {
		if !leavesEverything && !isAncestorOrSelf(c.source, leaf) {
			continue
		}
		boundary := lcaRep(leaf, c.dest)
		for cur := leaf; cur != nil && cur != boundary; cur = cur.Superstate {
			c.exitSet[cur] = struct{}{}
		}
	}
}

// isInside reports whether state is the composite itself or one of its
// active descendants.
func isInside(state, composite *stateRepresentation) bool {
	return isAncestorOrSelf(composite, state)
}

func parallelCandidatesConflict(a, b *parallelCandidate) bool {
	if len(a.exitSet) != 0 && len(b.exitSet) != 0 {
		for state := range a.exitSet {
			if _, ok := b.exitSet[state]; ok {
				return true
			}
		}
	}
	for state := range a.exitSet {
		if isAncestorOrSelf(state, b.source) {
			return true
		}
	}
	for state := range b.exitSet {
		if isAncestorOrSelf(state, a.source) {
			return true
		}
	}
	return false
}

func candidatePriority(c *parallelCandidate) (int, int) {
	return -c.declaring.depth(), c.region
}

func (sm *StateMachine) resolveCandidates(ctx context.Context, candidates []*parallelCandidate, leaves []*stateRepresentation) []*parallelCandidate {
	composite := sm.parallelComposite(leaves)
	for _, c := range candidates {
		computeExitSet(c, leaves, composite)
	}
	resolved := make([]*parallelCandidate, len(candidates))
	copy(resolved, candidates)
	sort.SliceStable(resolved, func(i, j int) bool {
		di, ri := candidatePriority(resolved[i])
		dj, rj := candidatePriority(resolved[j])
		if di != dj {
			return di < dj
		}
		return ri < rj
	})
	var retained []*parallelCandidate
	for _, c := range resolved {
		conflict := false
		for _, kept := range retained {
			if parallelCandidatesConflict(c, kept) {
				conflict = true
				break
			}
		}
		if !conflict {
			retained = append(retained, c)
		}
	}
	return retained
}

func ancestorsOf(leaf *stateRepresentation) []*stateRepresentation {
	var out []*stateRepresentation
	for cur := leaf; cur != nil; cur = cur.Superstate {
		out = append(out, cur)
	}
	return out
}

func stateSet(leaves []*stateRepresentation) map[*stateRepresentation]struct{} {
	set := make(map[*stateRepresentation]struct{})
	for _, leaf := range leaves {
		for _, sr := range ancestorsOf(leaf) {
			set[sr] = struct{}{}
		}
	}
	return set
}

func (sm *StateMachine) buildPlan(ctx context.Context, candidates []*parallelCandidate, leaves []*stateRepresentation) *parallelPlan {
	plan := &parallelPlan{}
	plan.retained = sm.resolveCandidates(ctx, candidates, leaves)

	// Resolve expansions before anything runs, so an invalid destination is
	// reported before any action executes.
	for _, c := range plan.retained {
		if c.kind != candidateTransition || c.dest == nil {
			continue
		}
		c.expansion = sm.expandDestination(c.dest)
	}

	composite := sm.parallelComposite(leaves)
	sharedReplacement := false
	var sharedDest *stateRepresentation
	for _, c := range plan.retained {
		if c.kind != candidateTransition || c.dest == nil {
			continue
		}
		switch {
		case c.dest.IsParallel() || !sameRegionAs(c, composite, leaves):
			sharedReplacement = true
			sharedDest = c.dest
		case composite != nil && c.source != composite && isAncestorOrSelf(c.source, composite):
			sharedReplacement = true
			sharedDest = c.dest
		}
		if sharedReplacement {
			break
		}
	}

	if sharedReplacement {
		plan.newLeaves = sm.expandDestination(sharedDest)
	} else {
		plan.newLeaves = append([]*stateRepresentation(nil), leaves...)
		for _, c := range plan.retained {
			if c.kind != candidateTransition || c.dest == nil {
				continue
			}
			if len(c.expansion) != 1 {
				panic(fmt.Sprintf("stateless: Parallel region transition from '%v' must lead to a single leaf.", c.source.State))
			}
			if c.region < 0 || c.region >= len(plan.newLeaves) {
				panic(fmt.Sprintf("stateless: Invalid parallel region index %d.", c.region))
			}
			plan.newLeaves[c.region] = c.expansion[0]
		}
	}

	// Exit states: union of retained exit sets, deduplicated. When the whole
	// active configuration is replaced (a transition leaves the parallel
	// composite or starts at a shared ancestor), every active region is
	// exited, not only the initiating one.
	exitSet := make(map[*stateRepresentation]struct{})
	if sharedReplacement {
		for _, leaf := range leaves {
			var boundary *stateRepresentation
			if sharedDest != nil {
				boundary = lcaRep(leaf, sharedDest)
			}
			for cur := leaf; cur != nil && cur != boundary; cur = cur.Superstate {
				exitSet[cur] = struct{}{}
			}
		}
	} else {
		for _, c := range plan.retained {
			for sr := range c.exitSet {
				exitSet[sr] = struct{}{}
			}
		}
	}
	for sr := range exitSet {
		plan.exitStates = append(plan.exitStates, sr)
	}
	sort.SliceStable(plan.exitStates, func(i, j int) bool {
		di, ri := plan.exitStates[i].depth(), regionIndexFor(plan.exitStates[i], leaves, composite)
		dj, rj := plan.exitStates[j].depth(), regionIndexFor(plan.exitStates[j], leaves, composite)
		if di != dj {
			return di > dj
		}
		return ri < rj
	})

	// Entry states: every new active state that is not already active, plus
	// any state re-entered after having been exited during this macrostep.
	oldSet := stateSet(leaves)
	entrySet := make(map[*stateRepresentation]struct{})
	for _, leaf := range plan.newLeaves {
		for _, sr := range ancestorsOf(leaf) {
			_, active := oldSet[sr]
			_, wasExited := exitSet[sr]
			if !active || wasExited {
				entrySet[sr] = struct{}{}
			}
		}
	}
	for sr := range entrySet {
		plan.entryStates = append(plan.entryStates, sr)
	}
	sort.SliceStable(plan.entryStates, func(i, j int) bool {
		di, ri := plan.entryStates[i].depth(), regionIndexFor(plan.entryStates[i], plan.newLeaves, composite)
		dj, rj := plan.entryStates[j].depth(), regionIndexFor(plan.entryStates[j], plan.newLeaves, composite)
		if di != dj {
			return di < dj
		}
		return ri < rj
	})

	// Associate an entry state with the retained candidate that introduced it.
	plan.entryTrans = make(map[*stateRepresentation]Transition)
	for _, c := range plan.retained {
		if c.kind != candidateTransition || c.dest == nil {
			continue
		}
		for _, leaf := range c.expansion {
			for _, sr := range ancestorsOf(leaf) {
				if _, needs := entrySet[sr]; !needs {
					continue
				}
				if _, done := plan.entryTrans[sr]; !done {
					plan.entryTrans[sr] = Transition{Source: c.transition.Source, Destination: sr.State, Trigger: c.transition.Trigger}
				}
			}
		}
	}
	return plan
}

func regionIndexFor(rep *stateRepresentation, leaves []*stateRepresentation, composite *stateRepresentation) int {
	if composite != nil && isAncestorOrSelf(rep, composite) {
		return 0
	}
	for i, leaf := range leaves {
		if isAncestorOrSelf(rep, leaf) {
			return i
		}
	}
	return 0
}

func (sm *StateMachine) internalFireParallel(ctx context.Context, trigger Trigger, args ...any) error {
	candidates, unmet, leaves, err := sm.collectCandidates(ctx, trigger, args...)
	if err != nil {
		return err
	}
	if len(candidates) == 0 {
		state := lcaState(leaves)
		var unmetGuards []string
		if unmet.Handler != nil {
			unmetGuards = unmet.UnmetGuardConditions
		}
		return sm.unhandledTriggerAction(ctx, state, trigger, unmetGuards)
	}
	plan := sm.buildPlan(ctx, candidates, leaves)
	if len(plan.retained) == 0 {
		return nil
	}
	return sm.executePlan(ctx, plan, trigger, args...)
}

func (sm *StateMachine) executePlan(ctx context.Context, plan *parallelPlan, trigger Trigger, args ...any) error {
	var firstErr error
	record := func(err error) {
		if err != nil && firstErr == nil {
			firstErr = err
		}
	}

	// 1. Transitioning notifications for retained transition candidates.
	eventCandidates := make([]*parallelCandidate, 0, len(plan.retained))
	for _, c := range plan.retained {
		if c.kind == candidateTransition && c.dest != nil {
			eventCandidates = append(eventCandidates, c)
			callEvents(sm.onTransitioningEvents, ctx, c.transition)
		}
	}

	// 2. Exit actions, deepest first, region order for ties.
	exitTrans := make(map[*stateRepresentation]Transition)
	for _, c := range plan.retained {
		if c.kind != candidateTransition || c.dest == nil {
			continue
		}
		for sr := range c.exitSet {
			if _, ok := exitTrans[sr]; !ok {
				exitTrans[sr] = c.transition
			}
		}
	}
	for _, sr := range plan.exitStates {
		tr, ok := exitTrans[sr]
		if !ok {
			tr = Transition{Trigger: trigger}
		}
		record(sr.executeExitActions(ctx, tr, args...))
	}

	// 3. Commit the complete new active configuration before entries run.
	record(sm.commitActiveLeaves(plan.newLeaves, ctx, args...))

	// 4. Entry actions, shallowest first, region order for ties.
	for _, sr := range plan.entryStates {
		tr, ok := plan.entryTrans[sr]
		if !ok {
			tr = Transition{Trigger: trigger}
		}
		record(sr.executeEntryActions(ctx, tr, args...))
	}

	// 5. Internal actions for retained internal candidates.
	for _, c := range plan.retained {
		if c.kind != candidateInternal {
			continue
		}
		h, ok := c.handler.(*internalTriggerBehaviour)
		if !ok {
			continue
		}
		tr := Transition{Source: c.source.State, Destination: c.source.State, Trigger: trigger}
		record(h.Execute(ctx, tr, args...))
	}

	// 6. Transitioned notifications, after the configuration is complete.
	for _, c := range eventCandidates {
		dest := c.transition.Destination
		if c.dest != nil && !c.dest.IsParallel() && len(c.expansion) != 0 {
			dest = c.expansion[0].State
		}
		callEvents(sm.onTransitionedEvents, ctx, Transition{Source: c.transition.Source, Destination: dest, Trigger: trigger})
	}
	return firstErr
}

// permittedTriggersParallel returns triggers that yield at least one retained
// candidate in any active region, matching CanFire's arbitration. The returned
// order follows the library's existing precedent and is not guaranteed stable.
func (sm *StateMachine) permittedTriggersParallel(ctx context.Context, args ...any) ([]Trigger, error) {
	leaves, err := sm.activeLeavesOrCurrent(ctx)
	if err != nil {
		return nil, err
	}
	all := make(map[Trigger]struct{})
	for _, leaf := range leaves {
		for _, sr := range ancestorsOf(leaf) {
			for trigger := range sr.TriggerBehaviours {
				all[trigger] = struct{}{}
			}
		}
	}
	var triggers []Trigger
	for trigger := range all {
		ok, err := sm.canFireParallel(ctx, trigger, args...)
		if err != nil {
			return nil, err
		}
		if ok {
			triggers = append(triggers, trigger)
		}
	}
	return triggers, nil
}

func (sm *StateMachine) canFireParallel(ctx context.Context, trigger Trigger, args ...any) (bool, error) {
	candidates, _, _, err := sm.collectCandidates(ctx, trigger, args...)
	if err != nil {
		return false, err
	}
	if len(candidates) == 0 {
		return false, nil
	}
	leaves, err := sm.activeLeavesOrCurrent(ctx)
	if err != nil {
		return false, err
	}
	// Build the same plan Fire would, validating destinations and resolving
	// conflicts, but execute none of its actions.
	plan := sm.buildPlan(ctx, candidates, leaves)
	return len(plan.retained) != 0, nil
}
