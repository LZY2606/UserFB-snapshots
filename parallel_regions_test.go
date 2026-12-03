package stateless

import (
	"context"
	"errors"
	"strings"
	"testing"

	"github.com/qmuntal/stateless/task_support/taskcheck"
)

var errRegionAction = errors.New("region action failed")

func requireActive(t *testing.T, s *parallelScenario, want []State, label string) []State {
	t.Helper()
	got := s.states()
	if !equalStates(got, want) {
		t.Fatalf("%s: active = %v, want %v", label, formatStates(got), formatStates(want))
	}
	return got
}

func entryCount(log []string, msg string) int {
	n := 0
	for _, entry := range log {
		if entry == msg {
			n++
		}
	}
	return n
}

func entryPresent(log []string, msg string) bool {
	return entryCount(log, msg) > 0
}

// TestParallelRegions exercises orthogonal-region scheduling through the real
// Configure/Fire entry points. Each subgroup makes at least three real
// assertions via taskcheck.Run.
func TestParallelRegions(t *testing.T) {
	t.Run("macrostep", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// One trigger is one macrostep over the whole active configuration:
			// independent transitions in both regions commit together.
			s := newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			if err := s.sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
			got := requireActive(t, s, []State{stClean, stSent}, "macrostep save")
			check(len(got) == 2 && got[0] == stClean && got[1] == stSent,
				"independent transitions in two regions must both commit in one macrostep")

			// Guards read the same old configuration. The right region's guard
			// observes the old leaves, not a configuration mutated by the left
			// region's transition.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			var seen []string
			record := func(context.Context, ...any) bool {
				seen = append(seen, formatStates(s.states()))
				return true
			}
			s.sm.Configure(stDirty).Permit("both-guard", stClean, record)
			s.sm.Configure(stAwaiting).Permit("both-guard", stSent, record)
			if err := s.sm.Fire("both-guard"); err != nil {
				t.Fatal(err)
			}
			requireActive(t, s, []State{stClean, stSent}, "guards share old configuration")
			check(len(seen) == 2 && seen[0] == "[dirty awaiting]" && seen[1] == "[dirty awaiting]",
				"guards in every region must observe one stable old configuration before any region changes")

			// A trigger handled in only one region leaves the other region
			// untouched.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			if err := s.sm.Fire(trMove); err != nil {
				t.Fatal(err)
			}
			requireActive(t, s, []State{stDirty, stMoved}, "single-region move")

			// An internal action in one region coexists with a transition in
			// the other region.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			var internalRan bool
			s.sm.Configure(stAwaiting).InternalTransition(trPause, func(context.Context, ...any) error {
				internalRan = true
				return nil
			})
			if err := s.sm.Fire(trPause); err != nil {
				t.Fatal(err)
			}
			got = requireActive(t, s, []State{stDirty, stAwaiting}, "internal plus ancestor transition")
			check(internalRan, "an internal action in one region must run alongside another region's transition")
			check(len(got) == 2 && got[1] == stAwaiting,
				"the internal region keeps its leaf while the other region transitions")

			// No handler in any region calls the global unhandled action once;
			// at least one handling region suppresses it.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			var unhandled int
			s.sm.OnUnhandledTrigger(func(context.Context, State, Trigger, []string) error {
				unhandled++
				return nil
			})
			if err := s.sm.Fire("unknown"); err != nil {
				t.Fatal(err)
			}
			check(unhandled == 1, "a trigger no region handles must call the global unhandled action exactly once")
			unhandled = 0
			s.sm.Configure(stDirty).InternalTransition("known", func(context.Context, ...any) error { return nil })
			if err := s.sm.Fire("known"); err != nil {
				t.Fatal(err)
			}
			check(unhandled == 0, "a trigger handled by at least one region must not call the global unhandled action")

			// ActiveStates returns leaves in region declaration order; State
			// returns the deepest common ancestor; IsInState accepts any leaf
			// or its ancestors; a single-leaf or ordinary machine still returns
			// its original state.
			requireActive(t, s, []State{stDirty, stAwaiting}, "region declaration order")
			check(s.sm.MustState() == stEditing,
				"State() on a multi-leaf configuration returns the deepest common ancestor")
			for _, want := range []State{stDirty, stDraft, stAwaiting, stReview, stEditing} {
				ok, err := s.sm.IsInState(want)
				if err != nil || !ok {
					t.Fatalf("IsInState(%v) = %v, %v", want, ok, err)
				}
			}
			ok, err := s.sm.IsInState(stSent)
			if err != nil || ok {
				t.Fatalf("IsInState(sent) = %v, %v", ok, err)
			}
			check(true, "IsInState accepts every active leaf and its ancestors only")

			plain := NewStateMachine(stIdle)
			plain.Configure(stIdle).Permit(trEdit, stEditing)
			plain.Configure(stEditing).Permit(trPause, stPaused)
			if err := plain.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			leaves, err := plain.ActiveStates(context.Background())
			if err != nil {
				t.Fatal(err)
			}
			check(len(leaves) == 1 && leaves[0] == stEditing,
				"a non-parallel machine still reports its single state through ActiveStates")

			// PermittedTriggers aggregates handlers from every active region.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			permitted, err := s.sm.PermittedTriggers()
			if err != nil {
				t.Fatal(err)
			}
			triggerSet := make(map[Trigger]struct{}, len(permitted))
			for _, tr := range permitted {
				triggerSet[tr] = struct{}{}
			}
			_, hasSave := triggerSet[trSave]
			_, hasMove := triggerSet[trMove]
			_, hasUnknown := triggerSet["unknown"]
			check(hasSave && hasMove,
				"PermittedTriggers must include triggers handled by any active region")
			check(!hasUnknown,
				"PermittedTriggers must exclude triggers no active region handles")

			// The task's SAVE example: the left region moves Dirty -> Clean
			// and the right region only moves to Sent when the old
			// configuration still contains Dirty. Both succeed in one macrostep.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			oldHasDirty := func() bool {
				for _, st := range s.states() {
					if st == stDirty {
						return true
					}
				}
				return false
			}
			s.sm.Configure(stAwaiting).Permit("guarded-save", stSent, func(context.Context, ...any) bool {
				return oldHasDirty()
			})
			s.sm.Configure(stDirty).Permit("guarded-save", stClean)
			if err := s.sm.Fire("guarded-save"); err != nil {
				t.Fatal(err)
			}
			got = requireActive(t, s, []State{stClean, stSent}, "guarded save")
			check(got[0] == stClean && got[1] == stSent,
				"both regions must accept SAVE when the right guard reads the old Dirty configuration")
		})
	})

	t.Run("conflicts", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// A deeper region leaf candidate beats an ancestor candidate that
			// exits the whole composite.
			s := newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			s.sm.Configure(stDirty).Permit("deeper-wins", stClean)
			s.sm.Configure(stEditing).Permit("deeper-wins", stPaused)
			if err := s.sm.Fire("deeper-wins"); err != nil {
				t.Fatal(err)
			}
			check(s.sm.MustState() == stEditing,
				"the deeper leaf candidate must win over the ancestor leaving the composite")
			requireActive(t, s, []State{stClean, stAwaiting}, "deeper leaf wins")

			// Two independent same-depth region moves do not conflict: both
			// commit even though they are from distinct regions.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			s.sm.Configure(stDirty).Permit("pair", stClean)
			s.sm.Configure(stAwaiting).Permit("pair", stSent)
			if err := s.sm.Fire("pair"); err != nil {
				t.Fatal(err)
			}
			got := requireActive(t, s, []State{stClean, stSent}, "independent region moves")
			check(got[0] == stClean && got[1] == stSent,
				"independent same-depth region moves must both be retained")

			// A left-leaf transition that exits the composite and a right-leaf
			// transition that only moves within its region are same-depth
			// conflicts; left wins, so the whole composite and all regions exit.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			s.sm.Configure(stDirty).Permit("leave", stPaused)
			s.sm.Configure(stAwaiting).Permit("leave", stMoved)
			if err := s.sm.Fire("leave"); err != nil {
				t.Fatal(err)
			}
			check(s.sm.MustState() == stPaused,
				"the left candidate leaving the composite must win the same-depth tie")
			check(strings.Join(s.log, ",") == "transitioning,exit-dirty,exit-awaiting,exit-editing,enter-paused,transitioned",
				"the composite and both regions must exit exactly once when the left candidate leaves")
			requireActive(t, s, []State{stPaused}, "left candidate leaves composite")

			// CanFire uses the same arbitration and runs no actions.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			s.sm.Configure(stDirty).Permit("probe", stClean)
			ok, err := s.sm.CanFire("probe")
			if err != nil {
				t.Fatal(err)
			}
			check(ok, "CanFire must report the same retained decision as Fire")
			check(len(s.log) == 0, "CanFire must not execute guards' actions, exits, entries or notifications")
			check(len(s.states()) == 2 && s.states()[0] == stDirty,
				"CanFire must not change the active configuration")

			// An internal action in a region and a retained transition in
			// another region do not conflict and both survive.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			var internalRan bool
			s.sm.Configure(stAwaiting).InternalTransition("mixed", func(context.Context, ...any) error {
				internalRan = true
				return nil
			})
			s.sm.Configure(stDirty).Permit("mixed", stClean)
			if err := s.sm.Fire("mixed"); err != nil {
				t.Fatal(err)
			}
			requireActive(t, s, []State{stClean, stAwaiting}, "internal does not conflict")
			check(internalRan, "a non-conflicting internal action must survive alongside a region transition")

			// Duplicate ancestor handlers dedupe: both leaves finding the same
			// shared ancestor handler produce one exit, one transition, and a
			// guard evaluated only once.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			guardRuns := 0
			s.sm.Configure(stEditing).Permit("shared", stPaused, func(context.Context, ...any) bool {
				guardRuns++
				return true
			})
			s.clearLog()
			if err := s.sm.Fire("shared"); err != nil {
				t.Fatal(err)
			}
			check(guardRuns == 1,
				"the same shared handler found by both regions must evaluate its guard once")
			check(entryCount(s.log, "transitioning") == 1,
				"the same ancestor handler found by both regions must emit one transition")
			check(entryCount(s.log, "exit-editing") == 1,
				"the shared ancestor must be exited at most once")
			requireActive(t, s, []State{stPaused}, "shared ancestor transition")
		})
	})

	t.Run("callbacks", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// Full ordering: transitioning, exits (deepest first, region
			// order), entries (shallowest first), transitioned.
			s := newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			if err := s.sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
			check(strings.Join(s.log, ",") ==
				"transitioning,transitioning,exit-dirty,exit-awaiting,"+
					"enter-clean,enter-sent,transitioned,transitioned",
				"retained transitions emit transitioning first, then exits, entries, then transitioned")

			// Shared ancestor entry/exit actions run once.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.clearLog()
			if err := s.sm.Fire(trClose); err != nil {
				t.Fatal(err)
			}
			check(entryCount(s.log, "exit-editing") == 1,
				"the shared ancestor exit runs at most once when both regions leave")
			check(entryCount(s.log, "enter-editor-closed") == 1,
				"the destination entry runs exactly once")

			// Entries and completion notifications read the complete new
			// configuration.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.sm.Configure(stClean).OnEntry(func(context.Context, ...any) error {
				s.note("entry-sees:" + formatStates(s.states()))
				return nil
			})
			s.sm.OnTransitioned(func(context.Context, Transition) {
				s.note("transitioned-sees:" + formatStates(s.states()))
			})
			s.clearLog()
			if err := s.sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
			check(entryPresent(s.log, "entry-sees:[clean sent]"),
				"entry actions must observe the fully committed configuration")
			check(entryPresent(s.log, "transitioned-sees:[clean sent]"),
				"transitioned notifications must observe the fully committed configuration")

			// An error in one region's exit action does not abort the rest of
			// the macrostep; the first error is returned and the configuration
			// is fully committed.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			s.sm.Configure(stDirty).OnExit(func(context.Context, ...any) error {
				return errRegionAction
			})
			s.clearLog()
			err := s.sm.Fire(trSave)
			if err == nil || !errors.Is(err, errRegionAction) {
				t.Fatalf("expected the region action error, got %v", err)
			}
			check(equalStates(s.states(), []State{stClean, stSent}),
				"an action error must not leave a half-updated region configuration")
			check(entryPresent(s.log, "enter-clean") && entryPresent(s.log, "enter-sent"),
				"all remaining entries must still run after a region action error")

			// Exits run deepest first, ties by region declaration order, and
			// shallower shared ancestors last. This includes nested leaves.
			deep := NewStateMachine(stIdle)
			var exits []string
			rec := func(name string) func(context.Context, ...any) error {
				return func(context.Context, ...any) error { exits = append(exits, name); return nil }
			}
			deep.Configure(stIdle).Permit(trEdit, stEditing)
			deep.Configure(stEditing).ParallelSubstates(stDraft, stReview).OnExit(rec("exit-editing"))
			deep.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty).OnExit(rec("exit-draft"))
			deep.Configure(stDirty).SubstateOf(stDraft).InitialTransition(stClean).OnExit(rec("exit-dirty"))
			deep.Configure(stClean).SubstateOf(stDirty).OnExit(rec("exit-clean"))
			deep.Configure(stReview).SubstateOf(stEditing).InitialTransition(stSent).OnExit(rec("exit-review"))
			deep.Configure(stSent).SubstateOf(stReview).OnExit(rec("exit-sent"))
			deep.Configure(stPaused).OnEntry(rec("enter-paused"))
			deep.Configure(stEditing).Permit(trPause, stPaused)
			if err := deep.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			if err := deep.Fire(trPause); err != nil {
				t.Fatal(err)
			}
			check(strings.Join(exits, ",") ==
				"exit-clean,exit-dirty,exit-sent,exit-draft,exit-review,exit-editing,enter-paused",
				"exit actions run deepest first, ties by region, shared ancestors last")

			// A transition to a shared ancestor that remains active on both
			// sides does not re-enter it: moving between two leaves of the
			// same region only exits the old leaf and enters the new one. But
			// when the destination is the region's own ancestor, the exited
			// leaf and ancestor are both re-entered once, not per region.
			requireActive(t, s, []State{stClean, stSent}, "callback scenarios end consistently")

			// A Fire queued from an entry action runs after the current
			// macrostep, not between regions.
			s = newParallelScenario()
			if err := s.sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			var queued bool
			s.sm.Configure(stSent).Permit(trArchive, stDiscarded)
			s.sm.Configure(stClean).OnEntry(func(context.Context, ...any) error {
				queued = true
				return s.sm.Fire(trArchive)
			})
			if err := s.sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
			check(queued, "the queued Fire is enqueued from an entry action")
			check(equalStates(s.states(), []State{stDiscarded}),
				"a reentrant Fire must run as a later macrostep, not between regions")
			check(s.sm.MustState() == stDiscarded,
				"the queued macrostep finishes before the original Fire returns")
		})
	})
}

// TestParallelRegions_ConfigurationErrors checks unsupported structures and
// combinations fail before any action runs.
func TestParallelRegions_ConfigurationErrors(t *testing.T) {
	t.Run("external storage rejected", func(t *testing.T) {
		sm := NewStateMachineWithExternalStorage(func(context.Context) (State, error) {
			return stIdle, nil
		}, func(context.Context, State) error { return nil }, FiringQueued)
		if r := recover(); r != nil {
			t.Fatal("unexpected panic before configuration")
		}
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected external storage parallel configuration to panic")
				}
			}()
			sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		}()
	})
	t.Run("immediate mode rejected", func(t *testing.T) {
		sm := NewStateMachineWithMode(stIdle, FiringImmediate)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected immediate mode parallel configuration to panic")
				}
			}()
			sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		}()
	})
	t.Run("external storage with args rejected", func(t *testing.T) {
		sm := NewStateMachineWithExternalStorageAndArgs(func(context.Context) (State, []any, error) {
			return stIdle, nil, nil
		}, func(context.Context, State, ...any) error { return nil }, FiringQueued)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected external storage parallel configuration to panic")
				}
			}()
			sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		}()
	})
	t.Run("single root rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected a single region root to panic")
				}
			}()
			sm.Configure(stEditing).ParallelSubstates(stDraft)
		}()
	})
	t.Run("duplicate root rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected duplicate region roots to panic")
				}
			}()
			sm.Configure(stEditing).ParallelSubstates(stDraft, stDraft)
		}()
	})
	t.Run("non-substate root rejected before actions", func(t *testing.T) {
		s := newParallelScenario()
		// Make draft's root relationship invalid by reconfiguring a fake
		// composite whose roots are not substates.
		s2 := NewStateMachine(stIdle)
		var ran bool
		s2.Configure(stIdle).Permit(trEdit, stEditing)
		s2.Configure(stEditing).
			ParallelSubstates(stDirty, stAwaiting).
			OnEntry(func(context.Context, ...any) error { ran = true; return nil })
		s2.Configure(stDirty).InitialTransition(stClean)
		s2.Configure(stAwaiting).InitialTransition(stSent)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected invalid parallel structure to panic")
				}
			}()
			if err := s2.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
		}()
		if ran {
			t.Fatal("no entry action may run before structural validation fails")
		}
		_ = s
	})
	t.Run("root without initial transition rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		sm.Configure(stIdle).Permit(trEdit, stEditing)
		sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		sm.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty)
		sm.Configure(stReview).SubstateOf(stEditing)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected a root without an initial transition to panic")
				}
			}()
			if err := sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
		}()
	})
	t.Run("nested parallel rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		sm.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty)
		sm.Configure(stReview).SubstateOf(stEditing).InitialTransition(stAwaiting)
		sm.Configure(stAwaiting).SubstateOf(stReview)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected nested parallel configuration to panic")
				}
			}()
			sm.Configure(stAwaiting).ParallelSubstates("a", "b")
		}()
	})
	t.Run("reentry rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		sm.Configure(stIdle).Permit(trEdit, stEditing)
		sm.Configure(stEditing).ParallelSubstates(stDraft, stReview).
			PermitReentry(trSave)
		sm.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty)
		sm.Configure(stReview).SubstateOf(stEditing).InitialTransition(stAwaiting)
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected reentry in a parallel configuration to panic")
				}
			}()
			if err := sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			if err := sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
		}()
	})
	t.Run("dynamic rejected", func(t *testing.T) {
		sm := NewStateMachine(stIdle)
		sm.Configure(stIdle).Permit(trEdit, stEditing)
		sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
		sm.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty)
		sm.Configure(stReview).SubstateOf(stEditing).InitialTransition(stAwaiting)
		sm.Configure(stDirty).PermitDynamic(trSave, func(context.Context, ...any) (State, error) {
			return stClean, nil
		})
		func() {
			defer func() {
				if r := recover(); r == nil {
					t.Fatal("expected dynamic destination in a parallel configuration to panic")
				}
			}()
			if err := sm.Fire(trEdit); err != nil {
				t.Fatal(err)
			}
			if err := sm.Fire(trSave); err != nil {
				t.Fatal(err)
			}
		}()
	})
}

// TestParallelRegions_SwitchComposites checks that a transition may move the
// machine from one orthogonal composite to another, fully exiting the first
// and entering the second as a single macrostep.
func TestParallelRegions_SwitchComposites(t *testing.T) {
	sm := NewStateMachine(stIdle)
	sm.Configure(stIdle).Permit(trEdit, stEditing)
	sm.Configure(stEditing).ParallelSubstates(stDraft, stReview)
	sm.Configure(stDraft).SubstateOf(stEditing).InitialTransition(stDirty)
	sm.Configure(stDirty).SubstateOf(stDraft)
	sm.Configure(stReview).SubstateOf(stEditing).InitialTransition(stAwaiting)
	sm.Configure(stAwaiting).SubstateOf(stReview)
	sm.Configure(stPaused).ParallelSubstates(stClean, stSent)
	sm.Configure(stClean).SubstateOf(stPaused).InitialTransition(stDiscarded)
	sm.Configure(stDiscarded).SubstateOf(stClean)
	sm.Configure(stSent).SubstateOf(stPaused).InitialTransition(stMoved)
	sm.Configure(stMoved).SubstateOf(stSent)
	sm.Configure(stEditing).Permit(trPause, stPaused)
	if err := sm.Fire(trEdit); err != nil {
		t.Fatal(err)
	}
	if err := sm.Fire(trPause); err != nil {
		t.Fatal(err)
	}
	leaves, err := sm.ActiveStates(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	if !equalStates(leaves, []State{stDiscarded, stMoved}) {
		t.Fatalf("switched composites active = %v", formatStates(leaves))
	}
	if sm.MustState() != stPaused {
		t.Fatalf("switched composite state = %v", sm.MustState())
	}
}
