package stateless

import (
	"context"
	"fmt"
	"io"
	"os"
	"strings"
)

// parallelScenario builds a small, fully observable editing workflow used by
// the parallel regression suite and the runnable example. "Editing" is a
// parallel composite with a document region (Draft -> Dirty/Clean/Discarded)
// and a review region (Review -> Awaiting/Sent/Moved). Every lifecycle
// callback and notification appends to log in execution order.
type parallelScenario struct {
	sm  *StateMachine
	log []string
	out io.Writer
}

const (
	stIdle         = "idle"
	stEditing      = "editing"
	stDraft        = "draft"
	stDirty        = "dirty"
	stClean        = "clean"
	stDiscarded    = "discarded"
	stReview       = "review"
	stAwaiting     = "awaiting"
	stSent         = "sent"
	stMoved        = "moved"
	stPaused       = "paused"
	stEditorClosed = "editor-closed"

	trEdit    = "edit"
	trSave    = "save"
	trClose   = "close"
	trMove    = "move"
	trPause   = "pause"
	trArchive = "archive"
)

func (s *parallelScenario) note(msg string) { s.log = append(s.log, msg) }

func (s *parallelScenario) onEntry(msg string) func(context.Context, ...any) error {
	return func(context.Context, ...any) error { s.note(msg); return nil }
}

func (s *parallelScenario) onExit(msg string) func(context.Context, ...any) error {
	return func(context.Context, ...any) error { s.note(msg); return nil }
}

func (s *parallelScenario) states() []State {
	states, err := s.sm.ActiveStates(context.Background())
	if err != nil {
		return nil
	}
	return states
}

func (s *parallelScenario) clearLog() { s.log = nil }

func newParallelScenario() *parallelScenario {
	s := &parallelScenario{out: io.Discard}
	sm := NewStateMachine(stIdle)
	s.sm = sm

	sm.Configure(stIdle).Permit(trEdit, stEditing)

	// The parallel composite. Region roots are declared in this order; the
	// roots themselves are configured below, which is allowed because
	// structural validation happens before any action runs.
	sm.Configure(stEditing).
		ParallelSubstates(stDraft, stReview).
		Permit(trPause, stPaused).
		Permit(trClose, stEditorClosed).
		OnEntry(s.onEntry("enter-editing")).
		OnExit(s.onExit("exit-editing"))

	// Document region.
	sm.Configure(stDraft).
		SubstateOf(stEditing).
		InitialTransition(stDirty)
	sm.Configure(stDirty).
		SubstateOf(stDraft).
		Permit(trSave, stClean).
		OnEntry(s.onEntry("enter-dirty")).
		OnExit(s.onExit("exit-dirty"))
	sm.Configure(stClean).
		SubstateOf(stDraft).
		Permit(trArchive, stDiscarded).
		OnEntry(s.onEntry("enter-clean")).
		OnExit(s.onExit("exit-clean"))
	sm.Configure(stDiscarded).
		SubstateOf(stDraft).
		OnEntry(s.onEntry("enter-discarded")).
		OnExit(s.onExit("exit-discarded"))

	// Review region.
	sm.Configure(stReview).
		SubstateOf(stEditing).
		InitialTransition(stAwaiting)
	sm.Configure(stAwaiting).
		SubstateOf(stReview).
		Permit(trSave, stSent).
		Permit(trMove, stMoved).
		OnEntry(s.onEntry("enter-awaiting")).
		OnExit(s.onExit("exit-awaiting"))
	sm.Configure(stSent).
		SubstateOf(stReview).
		Permit(trMove, stMoved).
		OnEntry(s.onEntry("enter-sent")).
		OnExit(s.onExit("exit-sent"))
	sm.Configure(stMoved).
		SubstateOf(stReview).
		OnEntry(s.onEntry("enter-moved")).
		OnExit(s.onExit("exit-moved"))

	// Ordinary sink states outside the parallel composite.
	sm.Configure(stPaused).
		Permit(trEdit, stEditing).
		OnEntry(s.onEntry("enter-paused")).
		OnExit(s.onExit("exit-paused"))
	sm.Configure(stEditorClosed).
		Permit(trEdit, stEditing).
		OnEntry(s.onEntry("enter-editor-closed")).
		OnExit(s.onExit("exit-editor-closed"))

	sm.OnTransitioning(func(_ context.Context, tr Transition) {
		s.note("transitioning")
	})
	sm.OnTransitioned(func(_ context.Context, tr Transition) {
		s.note("transitioned")
	})
	return s
}

func formatStates(states []State) string {
	parts := make([]string, len(states))
	for i, st := range states {
		parts[i] = fmt.Sprint(st)
	}
	return "[" + strings.Join(parts, " ") + "]"
}

func equalStates(got, want []State) bool {
	if len(got) != len(want) {
		return false
	}
	for i := range got {
		if got[i] != want[i] {
			return false
		}
	}
	return true
}

// Example_parallelRegions is a runnable example that demonstrates the ordering
// rules of orthogonal regions: one trigger is one macrostep over the whole
// active configuration, independent region transitions commit together,
// guards read the same old configuration, and a transition leaving the
// composite exits every region exactly once.
func Example_parallelRegions() {
	s := newParallelScenario()
	s.out = os.Stdout

	fire := func(trigger string) {
		if err := s.sm.Fire(trigger); err != nil {
			fmt.Println("fire", trigger, "error:", err)
			return
		}
		fmt.Printf("%-8s active=%-22s state=%v\n", trigger, formatStates(s.states()), s.sm.MustState())
	}

	fire(trEdit)  // enters both regions: dirty + awaiting
	fire(trSave)  // left region dirty->clean, right region awaiting->sent
	fire(trMove)  // right region only: clean + moved
	fire(trClose) // leaves the composite from the shared ancestor

	// Output:
	// edit     active=[dirty awaiting]       state=editing
	// save     active=[clean sent]           state=editing
	// move     active=[clean moved]          state=editing
	// close    active=[editor-closed]        state=editor-closed
}
